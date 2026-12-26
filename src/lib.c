//
//  Copyright (C) 2011-2026  Nick Gasson
//  Copyright (C) 2026  Christos Gentsos
//
//  This program is free software: you can redistribute it and/or modify
//  it under the terms of the GNU General Public License as published by
//  the Free Software Foundation, either version 3 of the License, or
//  (at your option) any later version.
//
//  This program is distributed in the hope that it will be useful,
//  but WITHOUT ANY WARRANTY; without even the implied warranty of
//  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
//  GNU General Public License for more details.
//
//  You should have received a copy of the GNU General Public License
//  along with this program.  If not, see <http://www.gnu.org/licenses/>.
//

#include "util.h"
#include "common.h"
#include "array.h"
#include "diag.h"
#include "fbuf.h"
#include "hash.h"
#include "ident.h"
#include "lib.h"
#include "object.h"
#include "option.h"
#include "sha256.h"
#include "thread.h"
#include "tree.h"
#include "vlog/vlog-node.h"
#include "vlog/vlog-util.h"

#include <assert.h>
#include <limits.h>
#include <stdlib.h>
#include <ctype.h>
#include <string.h>
#include <inttypes.h>
#include <unistd.h>
#include <dirent.h>
#include <errno.h>
#include <time.h>
#include <fcntl.h>
#include <sys/types.h>
#include <sys/time.h>

typedef struct _search_path search_path_t;
typedef struct _lib_index   lib_index_t;
typedef struct _lib_list    lib_list_t;
typedef struct _lib_unit    lib_unit_t;

#define INDEX_FILE_MAGIC 0x55225511

struct _lib_unit {
   object_t     *object;
   ident_t       name;
   uint64_t      mtime;
   unit_meta_t   meta;
   lib_unit_t   *next;
   tree_kind_t   kind;
   bool          dirty;
   bool          error;
};

struct _lib_index {
   ident_t      name;
   tree_kind_t  kind;
   lib_index_t *next;
};

struct _lib {
   char         *path;
   ident_t       name;
   ghash_t      *lookup;
   lib_unit_t   *units;
   lib_index_t  *index;
   uint64_t      index_mtime;
   off_t         index_size;
   int           lock_fd;
   bool          readonly;
};

struct _lib_list {
   lib_t            item;
   lib_list_t      *next;
   vhdl_standard_t  standard;
};

struct _search_path {
   search_path_t *next;
   const char    *path;
};

static lib_t          work = NULL;
static lib_unit_t     lib_unit_missing;   // Negative-lookup sentinel in lib->lookup
static bool           scan_mode = false;
static ident_t       *scan_refs = NULL;
static unsigned       scan_nrefs = 0, scan_maxrefs = 0;
static lib_list_t    *loaded = NULL;
static search_path_t *search_paths = NULL;
static nvc_lock_t     lib_mtx = 0;
static int            lib_lock_owner = -1;
static unsigned       lib_lock_depth = 0;

static void lib_lock_enter(void)
{
   const int tid = thread_attached() ? thread_id() : -2;
   if (atomic_load(&lib_lock_owner) == tid) {
      lib_lock_depth++;
      return;
   }
   nvc_lock(&lib_mtx);
   atomic_store(&lib_lock_owner, tid);
   lib_lock_depth = 1;
}

static void lib_lock_exit(int *dummy)
{
   (void)dummy;
   assert(lib_lock_depth > 0);
   if (--lib_lock_depth == 0) {
      atomic_store(&lib_lock_owner, -1);
      nvc_unlock(&lib_mtx);
   }
}

#define SCOPED_LIB_LOCK()                                                   \
   int UNIQUE(__lib_locked) __attribute__((cleanup(lib_lock_exit), unused)) \
      = 0;                                                                  \
   lib_lock_enter()

static text_buf_t *lib_file_path(lib_t lib, const char *name);
static void lib_encode_file_name(ident_t id, text_buf_t *tb);

static const char *standard_suffix(vhdl_standard_t std)
{
   static const char *ext[] = {
      "87", "93", "00", "02", "08", "19"
   };

   assert(std < ARRAY_LEN(ext));
   return ext[std];
}

static ident_t upcase_name(const char *name)
{
   char *name_copy LOCAL = xstrdup(name);

   char *name_up = name_copy;
   for (char *p = name_up; *p != '\0'; p++)
      *p = toupper_iso88591(*p);

   char *last_dot = strrchr(name_up, '.');
   if (last_dot != NULL)
      *last_dot = '\0';

   return ident_new(name_up);
}

static void lib_add_to_index(lib_t lib, ident_t name, tree_kind_t kind)
{
   // Keep the index in sorted order to make library builds reproducible
   lib_index_t **it;
   for (it = &(lib->index);
        *it != NULL && ident_compare((*it)->name, name) < 0;
        it = &((*it)->next))
      ;

   if (*it != NULL && (*it)->name == name) {
      // Already in the index
      (*it)->kind = kind;
   }
   else {
      lib_index_t *new = xmalloc(sizeof(lib_index_t));
      new->name = name;
      new->kind = kind;
      new->next = *it;

      *it = new;
   }
}

static void lib_read_index(lib_t lib)
{
   fbuf_t *f = lib_fbuf_open(lib, "_index", FBUF_IN, FBUF_CS_NONE);
   if (f != NULL) {
      file_info_t info;
      if (!get_handle_info(fbuf_file_handle(f), &info))
         fatal_errno("%s", fbuf_file_name(f));

      const uint32_t magic = read_u32(f);
      if (magic != INDEX_FILE_MAGIC) {
         warnf("ignoring library index %s from an old version of " PACKAGE,
               fbuf_file_name(f));
         return;
      }

      lib->index_mtime = info.mtime;
      lib->index_size  = info.size;

      ident_rd_ctx_t ictx = ident_read_begin(f);
      lib_index_t **insert = &(lib->index);

      const int entries = read_u32(f);
      for (int i = 0; i < entries; i++) {
         ident_t name = ident_read(ictx);
         tree_kind_t kind = read_u16(f);
         assert(kind <= T_LAST_TREE_KIND);

         while (*insert && ident_compare((*insert)->name, name) < 0)
            insert = &((*insert)->next);

         if (*insert && (*insert)->name == name) {
            (*insert)->kind = kind;
            insert = &((*insert)->next);
         }
         else {
            lib_index_t *new = xmalloc(sizeof(lib_index_t));
            new->name = name;
            new->kind = kind;
            new->next = *insert;

            *insert = new;
            insert = &(new->next);
         }

         if (ghash_get(lib->lookup, name) == &lib_unit_missing)
            ghash_put(lib->lookup, name, NULL);
      }

      ident_read_end(ictx);
      fbuf_close(f, NULL);
   }
}

static uint32_t lib_name_hash(const void *key)
{
   return ident_hash((ident_t)key);
}

static bool lib_name_cmp(const void *a, const void *b)
{
   ident_t name_a = (ident_t)a, name_b = (ident_t)b;
   assert(name_a != name_b);   // Checked in ghash already

   if (ident_casecmp(name_a, name_b)) {
      // Unit names with extended identifiers that differ only in case
      // should not compare equal
      const char *astr = istr(name_a);
      const char *bstr = istr(name_b);

      bool inext = false;
      for (; *astr && *bstr; astr++, bstr++) {
         if (*astr == '\\' && *bstr == '\\')
            inext = !inext;
         else if (inext && *astr != *bstr)
            return false;
         else if (!inext && toupper_iso88591(*astr) != toupper_iso88591(*bstr))
            return false;
      }

      return true;
   }
   else
      return false;
}

static lib_t lib_init(const char *name, const char *rpath, int lock_fd)
{
   lib_t l = xcalloc(sizeof(struct _lib));
   l->name     = upcase_name(name);
   l->index    = NULL;
   l->lock_fd  = lock_fd;
   l->readonly = false;

   l->lookup = ghash_new(128, lib_name_hash, lib_name_cmp);

   char abspath[PATH_MAX];
   if (rpath == NULL)
      l->path = NULL;
   else if (realpath(rpath, abspath) == NULL)
      l->path = xstrdup(rpath);
   else
      l->path = xstrdup(abspath);

   lib_list_t *el = xcalloc(sizeof(lib_list_t));
   el->item     = l;
   el->next     = loaded;
   el->standard = standard();

   loaded = el;

   if (opt_get_verbose(OPT_LIB_VERBOSE, name))
      debugf("library %s at %s", istr(l->name), l->path);

   if (l->lock_fd == -1 && rpath != NULL) {
      LOCAL_TEXT_BUF lock_path = lib_file_path(l, "_NVC_LIB");

      // Try to open the lock file read-write as this is required for
      // exlusive locking on some NFS implementations
      if ((l->lock_fd = open(tb_get(lock_path), O_RDWR)) < 0
          && (errno == EACCES || errno == EPERM || errno == EROFS)) {
         // Try again in read-only mode
         l->lock_fd = open(tb_get(lock_path), O_RDONLY);
         l->readonly = true;
      }

      if (l->lock_fd < 0)
         fatal_errno("open: %s", tb_get(lock_path));

      file_read_lock(l->lock_fd);
   }

   lib_read_index(l);

   if (l->lock_fd != -1)
      file_unlock(l->lock_fd);

   return l;
}

static lib_index_t *lib_find_in_index(lib_t lib, ident_t name)
{
   lib_index_t *it;
   for (it = lib->index;
        (it != NULL) && (it->name != name);
        it = it->next)
      ;

   return it;
}

static void lib_obsolete_cb(object_t *obj, void *ctx)
{
   lib_unit_t *lu = ctx;

   diag_t *d = diag_new(DIAG_ERROR, &lu->object->loc);

   tree_t t1 = tree_from_object(lu->object);
   if (t1 != NULL)
      diag_printf(d, "%s ", class_str(class_of(t1)));
   else
      diag_printf(d, "design unit ");

   diag_printf(d, "%s depends on an obsolete version of ", istr(lu->name));

   ident_t name = object_ident(obj);
   if (lu->name == name) {
      diag_printf(d, "a design unit with the same name");
      diag_hint(d, NULL, "this is a caused by a circular dependency on the "
                "design unit being analysed");
   }
   else
      diag_printf(d, "%s", istr(name));

   diag_emit(d);
}

static bool lib_vlog_duplicate(object_t *old, object_t *new)
{
   if (opt_get_int(OPT_RELAXED))
      return false;

   vlog_node_t vold = vlog_from_object(old), vnew = vlog_from_object(new);
   if (vold == NULL || vnew == NULL)
      return false;

   switch (vlog_kind(vnew)) {
   case V_MODULE:
   case V_PRIMITIVE:
   case V_PROGRAM:
   case V_PACKAGE:
      break;
   default:
      return false;
   }

   // Names which differ only in case are distinct but share a library unit
   return vlog_kind(vold) == vlog_kind(vnew) && vlog_has_ident2(vold)
      && vlog_has_ident2(vnew) && vlog_ident2(vold) == vlog_ident2(vnew);
}

static void lib_mark_obsolete(lib_t lib, lib_unit_t *lu, object_t *new)
{
   if (lu->object == new)
      return;
   else if (lu->dirty && lib_vlog_duplicate(lu->object, new)) {
      // SystemVerilog has one name space for all definitions (3.13)
      diag_t *d = diag_new(DIAG_ERROR, &new->loc);
      diag_printf(d, "design unit %s is already defined", istr(lu->name));
      diag_hint(d, &new->loc, "duplicate definition is here");
      diag_hint(d, &(lu->object->loc), "previous definition is here");
      diag_hint(d, NULL, "with $bold$--relaxed$$ the latest definition "
                "replaces the previous one");
      diag_set_relaxable(d);
      diag_emit(d);
   }
   else if (lu->dirty) {
      diag_t *d = diag_new(DIAG_WARN, &new->loc);
      diag_printf(d, "design unit %s replaces a previously analysed unit "
                  "with the same name", istr(lu->name));
      diag_hint(d, &new->loc, "latest definition is here");
      diag_hint(d, &(lu->object->loc), "previous definition is now obsolete");
      diag_emit(d);
   }

   arena_set_obsolete(object_arena(lu->object), true);
}

static lib_unit_t *lib_put_aux(lib_t lib, object_t *object, bool dirty,
                               bool error, timestamp_t mtime,
                               const unit_meta_t *meta)
{
   assert(lib != NULL);

   tree_kind_t kind = T_LAST_TREE_KIND;
   ident_t name;
   tree_t tree;
   vlog_node_t vlog;
   if ((tree = tree_from_object(object))) {
      name = tree_ident(tree);
      kind = tree_kind(tree);
   }
   else if ((vlog = vlog_from_object(object)))
      name = vlog_ident(vlog);
   else
      fatal_trace("unexpected object class in lib_put_aux");

   assert(ident_until(name, '.') == lib->name);

   bool fresh = false;
   lib_unit_t *where = ghash_get(lib->lookup, name);
   if (where == NULL || where == &lib_unit_missing) {
      where = xcalloc(sizeof(lib_unit_t));
      fresh = true;
   }
   else
      lib_mark_obsolete(lib, where, object);

   where->object = object;
   where->name   = name;
   where->dirty  = dirty;
   where->error  = error;
   where->mtime  = mtime;
   where->kind   = kind;

   if (meta != NULL)
      where->meta = *meta;

   if (fresh) {
      lib_unit_t **it;
      for (it = &(lib->units); *it; it = &(*it)->next) {
         assert((*it)->object != object);
         assert((*it)->name != name);
      }
      *it = where;
   }

   lib_add_to_index(lib, name, where->kind);

   ghash_put(lib->lookup, name, where);

   return where;
}

static lib_t lib_open_at(const char *name, const char *path)
{
   if (access(path, F_OK) < 0)
      return NULL;

   char *marker LOCAL = xasprintf("%s" DIR_SEP "_NVC_LIB", path);
   if (access(marker, F_OK) < 0)
      return NULL;

   return lib_init(name, path, -1);
}

static lib_t lib_find_at(const char *name, const char *path)
{
   DIR *d = opendir(path);
   if (d == NULL)
      return NULL;

   char *best LOCAL = NULL;
   const char *std_suffix = standard_suffix(standard());
   const size_t namelen = strlen(name);

   struct dirent *e;
   while ((e = readdir(d))) {
      if (!isalpha(e->d_name[0]))
         continue;

      const char *dot = strchr(e->d_name, '.');
      if (dot != NULL) {
         if (namelen != dot - e->d_name)
            continue;
         else if (strncasecmp(name, e->d_name, namelen) != 0)
            continue;
         else if (strcmp(dot + 1, std_suffix) != 0)
            continue;
      }
      else {
         if (strcasecmp(name, e->d_name) != 0)
            continue;
         else if (best != NULL)
            continue;
      }

      free(best);
      best = xstrdup(e->d_name);
   }

   closedir(d);

   if (best == NULL)
      return NULL;

   LOCAL_TEXT_BUF dir = tb_new();
   tb_cat(dir, path);
   tb_cat(dir, DIR_SEP);
   tb_cat(dir, best);

   char *marker LOCAL = xasprintf("%s" DIR_SEP "_NVC_LIB", tb_get(dir));
   if (access(marker, F_OK) < 0)
      return NULL;

   return lib_init(name, tb_get(dir), -1);
}

static text_buf_t *lib_file_path(lib_t lib, const char *name)
{
   text_buf_t *tb = tb_new();
   tb_printf(tb, "%s" DIR_SEP "%s", lib->path, name);
   return tb;
}

static lib_t lib_loaded(ident_t name_i)
{
   if (ident_casecmp(name_i, well_known(W_WORK)) && work != NULL)
      return work;

   for (lib_list_t *it = loaded; it != NULL; it = it->next) {
      if (it->standard != standard())
         continue;
      else if (ident_casecmp(lib_name(it->item), name_i))
         return it->item;
   }

   return NULL;
}

lib_t lib_new(const char *spec)
{
   char *copy LOCAL = xstrdup(spec);

#ifdef __MINGW32__
   char *split = strchr(copy, ';');
   if (split == NULL) {
      split = strchr(copy, ':');

      // Ignore a leading drive letter in the path
      if (split == copy + 1 && (copy[2] == '/' || copy[2] == '\\'))
         split = NULL;
   }
#else
   char *split = strchr(copy, ':');
#endif

   const char *path, *name, *search = NULL;
   if (split == NULL) {
      // No colon in the argument means search in the given directory
      char *slash = strrchr(copy, *DIR_SEP) ?: strrchr(copy, '/');
      if (slash == NULL) {
         name = path = copy;
         search = ".";
      }
      else {
         *slash = '\0';
         name = slash + 1;
         path = spec;
         search = copy;
      }
   }
   else {
      // The string after the colon specifies the exact library path
      *split = '\0';
      name = copy;
      path = split + 1;
   }

   if (*name == '\0')
      fatal("library name cannot be empty");

   const char *last_dot = strrchr(name, '.');
   if (last_dot != NULL) {
      const char *ext = standard_suffix(standard());
      if (strcmp(last_dot + 1, ext) != 0)
         fatal("library directory suffix must be '%s' for this standard", ext);
   }

   for (const char *p = name; *p && p != last_dot; p++) {
      if (!isalnum_iso88591(*p) && (*p != '_'))
         fatal("invalid character '%c' in library name", *p);
   }

   ident_t name_i = upcase_name(name);
   lib_t lib = lib_loaded(name_i);
   if (lib != NULL)
      return lib;
   else if (search != NULL && (lib = lib_find_at(name, search)) != NULL)
      return lib;
   else if (search == NULL && (lib = lib_open_at(name, path)) != NULL)
      return lib;

   char *lockf LOCAL = xasprintf("%s" DIR_SEP "%s", path, "_NVC_LIB");

   bool existing = false;
   file_info_t dir_info;
   if (get_file_info(path, &dir_info)) {
      if (dir_info.type == FILE_DIR) {
         file_info_t lockf_info;
         existing = !get_file_info(lockf, &lockf_info);
      }
      else
         fatal("path %s already exists and is not a directory", path);
   }

   make_dir("%s", path);

   int fd = open(lockf, O_CREAT | O_EXCL | O_RDWR, 0777);
   if (fd < 0) {
      // If errno is EEXIST we raced with another process to create the
      // lock file.  Calling into lib_init with fd as -1 will cause it
      // to be opened again without O_CREAT.
      if (errno != EEXIST)
         fatal_errno("lib_new: %s", lockf);
   }
   else {
      file_write_lock(fd);

      if (existing) {
         // We cannot do this check above as we may be racing with another
         // process trying to create the library which has already made the
         // directory but not yet created the lock file
         warnf("directory %s already exists and is not an NVC library",
               path);
      }

      const char *marker = PACKAGE_STRING "\n";
      if (write(fd, marker, strlen(marker)) < 0)
         fatal_errno("write: %s", path);
   }

   return lib_init(name, path, fd);
}

bool lib_scan_active(void)
{
   return scan_mode;
}

void lib_set_scan_mode(bool on)
{
   scan_mode = on;
}

lib_t lib_new_memory(const char *spec)
{
   // Like lib_new but never touches the file system

   const char *colon = strchr(spec, ':');
   if (colon == NULL) {
      const char *slash = strrchr(spec, '/');
#ifdef __MINGW32__
      const char *bslash = strrchr(spec, '\\');
      if (bslash != NULL && (slash == NULL || bslash > slash))
         slash = bslash;
#endif
      char *name LOCAL = xstrdup(slash ? slash + 1 : spec);
      return lib_tmp(name);
   }
   else {
      char *name LOCAL = xstrndup(spec, colon - spec);
      return lib_tmp(name);
   }
}

void lib_scan_note(ident_t qual)
{
   if (!scan_mode)
      return;

   for (unsigned i = 0; i < scan_nrefs; i++) {
      if (scan_refs[i] == qual)
         return;
   }

   if (scan_nrefs == scan_maxrefs) {
      scan_maxrefs = MAX(16, scan_maxrefs * 2);
      scan_refs = xrealloc_array(scan_refs, scan_maxrefs, sizeof(ident_t));
   }

   scan_refs[scan_nrefs++] = qual;
}

const ident_t *lib_scan_refs(unsigned *count)
{
   *count = scan_nrefs;
   return scan_refs;
}

void lib_scan_clear(void)
{
   scan_nrefs = 0;
}

lib_t lib_tmp(const char *name)
{
   // For unit tests, avoids creating files
   return lib_init(name, NULL, -1);
}

static void push_path(const char *path)
{
   for (search_path_t *it = search_paths; it != NULL; it = it->next) {
      if (strcmp(it->path, path) == 0)
         return;
   }

   search_path_t *s = xmalloc(sizeof(search_path_t));
   s->next = search_paths;
   s->path = strdup(path);

   search_paths = s;
}

static void lib_default_search_paths(void)
{
#ifdef ENABLE_DEFAULT_PATHS
   if (search_paths == NULL) {
      LOCAL_TEXT_BUF tb = tb_new();
      get_lib_dir(tb);
      push_path(tb_get(tb));

      const char *home_env = getenv("HOME");
      if (home_env) {
         char *LOCAL path = xasprintf("%s/.%s/lib", home_env, PACKAGE);
         push_path(path);
      }

      char *LOCAL env_copy = NULL;
      const char *libpath_env = getenv("NVC_LIBPATH");
      if (libpath_env) {
         env_copy = strdup(libpath_env);

         char *save = NULL;
         // strtok_r skips empty entries but returns NULL for an empty string
         for (char *path_tok = strtok_r(env_copy, PATH_SEP, &save);
              path_tok != NULL;
              path_tok = strtok_r(NULL, PATH_SEP, &save))
            push_path(path_tok);
      }
   }
#endif
}

void lib_add_search_path(const char *path)
{
   lib_default_search_paths();
   push_path(path);
}

void lib_add_map(const char *name, const char *path)
{
   lib_t lib = lib_open_at(name, path);
   if (lib == NULL)
      warnf("library %s not found at %s", name, path);
}

void lib_print_search_paths(text_buf_t *tb)
{
   lib_default_search_paths();

   for (search_path_t *it = search_paths; it != NULL; it = it->next)
      tb_printf(tb, "\n  %s", it->path);
}

void lib_search_paths_to_diag(diag_t *d)
{
   lib_default_search_paths();

   LOCAL_TEXT_BUF tb = tb_new();
   tb_printf(tb, "library search path contains: ");

   for (search_path_t *it = search_paths; it != NULL; it = it->next)
      tb_printf(tb, "%s%s", it != search_paths ? ", " : "", it->path);

   diag_hint(d, NULL, "%s", tb_get(tb));
   diag_hint(d, NULL, "add additional directories to the search path with "
             "the $bold$-L$$ option");
}

static bool lib_scan_is_installed(ident_t name_i)
{
   // Libraries which are always installed with the tool and are
   // therefore safe to load while scanning
   static const char *const names[] = { "STD", "IEEE", "NVC", "VITAL" };

   for (size_t i = 0; i < ARRAY_LEN(names); i++) {
      if (strcmp(istr(name_i), names[i]) == 0)
         return true;
   }

   return false;
}

lib_t lib_find(ident_t name_i)
{
   SCOPED_LIB_LOCK();

   lib_t lib = lib_loaded(name_i);
   if (lib != NULL)
      return lib;

   if (scan_mode && !lib_scan_is_installed(name_i))
      return lib_tmp(istr(name_i));   // Empty placeholder

   lib_default_search_paths();

   const char *name_str = istr(name_i);
   for (search_path_t *it = search_paths; it != NULL; it = it->next) {
      if ((lib = lib_find_at(name_str, it->path)))
         break;
   }

   return lib;
}

static bool lib_unit_usable(lib_t lib, ident_t qual)
{
   // Loading a unit analysed using another standard revision is a fatal
   // error so check that without reading the whole unit

   lib_unit_t *lu = ghash_get(lib->lookup, qual);
   if (lu == &lib_unit_missing)
      return false;   // Known absent
   else if (lu != NULL)
      return true;    // Already loaded

   LOCAL_TEXT_BUF tb = tb_new();
   lib_encode_file_name(qual, tb);

   fbuf_t *f = lib_fbuf_open(lib, tb_get(tb), FBUF_IN, FBUF_CS_ADLER32);
   if (f == NULL) {
      if (lib_find_in_index(lib, qual) != NULL)
         return true;   // Let lib_get_aux report corrupt library
      if (lib->path != NULL)
         ghash_put(lib->lookup, qual, &lib_unit_missing);
      return false;   // Not found
   }

   // Same layout as written by lib_save and object_write
   const uint8_t tag = read_u8(f);
   (void)read_u32(f);   // Format digest
   const vhdl_standard_t std = fbuf_get_uint(f);

   fbuf_close(f, NULL);

   return tag == 'T' && std == standard();
}

static object_t *lib_search_unit(lib_t lib, ident_t unit,
                                 lib_accept_fn_t accept)
{
   ident_t qual = ident_prefix(lib_name(lib), unit, '.');
   if (!lib_unit_usable(lib, qual))
      return NULL;

   object_t *obj = lib_get_generic(lib, qual, NULL);
   return obj != NULL && (*accept)(obj) ? obj : NULL;
}

static object_t *lib_search_loaded(ident_t unit, lib_accept_fn_t accept,
                                   lib_t *where)
{
   for (lib_list_t *it = loaded; it != NULL; it = it->next) {
      if (it->standard != standard())
         continue;

      object_t *obj = lib_search_unit(it->item, unit, accept);
      if (obj != NULL) {
         if (where != NULL)
            *where = it->item;
         return obj;
      }
   }

   return NULL;
}

static int lib_compare_names(const void *a, const void *b)
{
   return strcmp(*(char *const *)a, *(char *const *)b);
}

object_t *lib_search_generic(ident_t unit, lib_accept_fn_t accept,
                             lib_t *where)
{
   // Find a design unit accepted by the callback in any library which is
   // already loaded or can be found on the library search path

   SCOPED_LIB_LOCK();

   object_t *obj = lib_search_loaded(unit, accept, where);
   if (obj != NULL)
      return obj;

   lib_default_search_paths();

   const char *std_suffix = standard_suffix(standard());

   for (search_path_t *sp = search_paths; sp != NULL; sp = sp->next) {
      DIR *d = opendir(sp->path);
      if (d == NULL)
         continue;

      // The order of directory entries depends on the file system so
      // sort them to get the same result on every machine
      A(char *) names = AINIT;

      struct dirent *e;
      while ((e = readdir(d))) {
         if (!isalpha(e->d_name[0]))
            continue;

         const char *dot = strchr(e->d_name, '.');
         if (dot != NULL && strcmp(dot + 1, std_suffix) != 0)
            continue;

         APUSH(names, xstrdup(e->d_name));
      }

      closedir(d);

      qsort(names.items, names.count, sizeof(char *), lib_compare_names);

      for (unsigned i = 0; obj == NULL && i < names.count; i++) {
         const char *dot = strchr(names.items[i], '.');
         const size_t len = dot ? dot - names.items[i]
            : strlen(names.items[i]);

         LOCAL_TEXT_BUF tb = tb_new();
         tb_catn(tb, names.items[i], len);
         tb_upcase(tb);

         ident_t name = ident_new(tb_get(tb));
         if (lib_loaded(name) != NULL)
            continue;

         lib_t lib = lib_find(name);
         if (lib == NULL)
            continue;

         if ((obj = lib_search_unit(lib, unit, accept))) {
            if (where != NULL)
               *where = lib;
         }
      }

      for (unsigned i = 0; i < names.count; i++)
         free(names.items[i]);
      ACLEAR(names);

      if (obj != NULL)
         return obj;
   }

   return NULL;
}

lib_t lib_require(ident_t name)
{
   lib_t lib = lib_find(name);
   if (lib == NULL) {
      diag_t *d = diag_new(DIAG_FATAL, NULL);
      diag_suppress(d, false);
      diag_printf(d, "required library %s not found", istr(name));
      lib_search_paths_to_diag(d);
      diag_emit(d);
      fatal_exit(EXIT_FAILURE);
   }

   return lib;
}

FILE *lib_fopen(lib_t lib, const char *name, const char *mode)
{
   assert(lib != NULL);
   LOCAL_TEXT_BUF path = lib_file_path(lib, name);
   return fopen(tb_get(path), mode);
}

fbuf_t *lib_fbuf_open(lib_t lib, const char *name,
                      fbuf_mode_t mode, fbuf_cs_t csum)
{
   assert(lib != NULL);
   if (lib->path == NULL)
      return NULL;   // Temporary library for unit test
   else {
      LOCAL_TEXT_BUF path = lib_file_path(lib, name);
      return fbuf_open(tb_get(path), mode, csum);
   }
}

void lib_free(lib_t lib)
{
   assert(lib != NULL);
   assert(lib != work);

   if (lib->lock_fd != -1)
      close(lib->lock_fd);

   for (lib_list_t **it = &loaded; *it; it = &((*it)->next)) {
      if ((*it)->item == lib) {
         lib_list_t *tmp = *it;
         *it = (*it)->next;
         free(tmp);
         break;
      }
   }

   while (lib->index) {
      lib_index_t *tmp = lib->index->next;
      free(lib->index);
      lib->index = tmp;
   }

   for (lib_unit_t *lu = lib->units, *tmp; lu; lu = tmp) {
      tmp = lu->next;
      free(lu);
   }
   ghash_free(lib->lookup);

   free(lib->path);
   free(lib);
}

void lib_destroy(lib_t lib)
{
   // This is convenience function for testing: remove all
   // files associated with a library

   assert(lib != NULL);

   close(lib->lock_fd);
   lib->lock_fd = -1;

   DIR *d = opendir(lib->path);
   if (d == NULL) {
      perror("opendir");
      return;
   }

   char buf[PATH_MAX];
   struct dirent *e;
   while ((e = readdir(d))) {
      if (e->d_name[0] != '.') {
         checked_sprintf(buf, sizeof(buf), "%s" DIR_SEP "%s",
                         lib->path, e->d_name);
         if (unlink(buf) < 0)
            fatal_errno("unlink");
      }
   }

   closedir(d);

   if (rmdir(lib->path) < 0)
      fatal_errno("rmdir");
}

lib_t lib_work(void)
{
   assert(work != NULL);
   return work;
}

void lib_set_work(lib_t lib)
{
   work = lib;
}

const char *lib_path(lib_t lib)
{
   assert(lib != NULL);
   return lib->path;
}

void lib_put(lib_t lib, tree_t unit)
{
   object_t *obj = tree_to_object(unit);
   lib_put_aux(lib, obj, true, false, get_real_time(), NULL);
}

void lib_put_vlog(lib_t lib, vlog_node_t module)
{
   assert(is_top_level(module));
   object_t *obj = vlog_to_object(module);
   lib_put_aux(lib, obj, true, false, get_real_time(), NULL);
}

void lib_put_meta(lib_t lib, tree_t unit, const unit_meta_t *meta)
{
   object_t *obj = tree_to_object(unit);
   lib_put_aux(lib, obj, true, false, get_real_time(), meta);
}

void lib_put_error(lib_t lib, tree_t unit)
{
   object_t *obj = tree_to_object(unit);
   lib_put_aux(lib, obj, true, true, get_real_time(), NULL);
}

static void lib_encode_file_name(ident_t id, text_buf_t *tb)
{
   // Encode extended identifiers in file names using the hexadecimal
   // value of the ISO-8859-1 code points to avoid illegal characters
   // and case sensitivity issues on Windows and macOS

   const size_t start = tb_len(tb);

   bool esc = false;
   for (const char *p = istr(id); *p; p++) {
      if (*p == '\\') {
         esc = !esc;
         tb_append(tb, '+');
      }
      else if (esc)
         tb_printf(tb, "%02x", *p);
      else if ((*p == '.' && strcmp(p, ".elab") == 0)
               || (*p == '-' && strcmp(p, "-body") == 0)) {
         // TODO: remove these special cases
         tb_cat(tb, p);
         break;
      }
      else
         tb_append(tb, toupper_iso88591(*p));
   }

   // Keep encoded unit file names well under NAME_MAX (255) so suffixes
   // such as .mir, variant digests, and temporary extensions always fit.
   // Short names are left untouched to preserve library compatibility.
   const size_t max_len = 192;
   const size_t len = tb_len(tb) - start;
   if (len > max_len) {
      uint8_t digest[32];
      sha256_hash(tb_get(tb) + start, len, digest);

      tb_trim(tb, start + max_len - 17);
      tb_append(tb, '_');
      for (int i = 0; i < 8; i++)
         tb_printf(tb, "%02x", digest[i]);
   }
}

static void lib_read_meta(fbuf_t *f, unit_meta_t *meta)
{
   const size_t len = fbuf_get_uint(f);
   if (len > 0) {
      meta->cover_file = xmalloc(len + 1);
      read_raw(meta->cover_file, len + 1, f);
   }

   // Flags share this field so that the format has not changed
   const uint64_t flags = fbuf_get_uint(f);
   meta->no_collapse = flags & 1;
   meta->debug_stmts = (flags >> 1) & 1;
   meta->black_boxes = (flags >> 2) & 1;
   meta->rtl_islands = (flags >> 3) & 3;
   meta->two_state = (flags >> 5) & 3;
   meta->island_spec = (flags >> 7) & 1;
   meta->sv_auto = (flags >> 8) & 1;
   meta->sv_auto_kept = (flags >> 9) & 1;
   meta->two_state_time0 = (flags >> 10) & 1;
   meta->no_specify = (flags >> 11) & 1;
   meta->no_timing_checks = (flags >> 12) & 1;
   meta->delay_select = (flags >> 13) & 3;
   meta->sv_core = (flags >> 15) & 1;
   meta->vhdl_engine = (flags >> 16) & 3;
}

static A(char *) superseded_files = AINIT;

static char *lib_file_key(const char *file)
{
   char *real = realpath(file, NULL);
   return real != NULL ? real : xstrdup(file);
}

void lib_supersede_file(const char *file)
{
   // Design units from this source file are about to be analysed again
   // so ignore any copy of them left in the library by an earlier run
   char *key = lib_file_key(file);
   for (unsigned i = 0; i < superseded_files.count; i++) {
      if (strcmp(superseded_files.items[i], key) == 0) {
         free(key);
         return;
      }
   }

   APUSH(superseded_files, key);
}

static bool lib_is_superseded(object_t *obj)
{
   if (superseded_files.count == 0)
      return false;

   const char *file = loc_file_str(&(obj->loc));
   if (file == NULL)
      return false;

   char *key = lib_file_key(file);
   bool found = false;
   for (unsigned i = 0; !found && i < superseded_files.count; i++)
      found = strcmp(superseded_files.items[i], key) == 0;
   free(key);
   return found;
}

static lib_unit_t *lib_read_unit(lib_t lib, ident_t id, bool *stale)
{
   LOCAL_TEXT_BUF tb = tb_new();
   lib_encode_file_name(id, tb);

   fbuf_t *f = lib_fbuf_open(lib, tb_get(tb), FBUF_IN, FBUF_CS_ADLER32);
   if (f == NULL)
      return NULL;

   file_info_t info;
   if (!get_handle_info(fbuf_file_handle(f), &info))
      fatal_errno("%s", tb_get(tb));

   ident_rd_ctx_t ident_ctx = ident_read_begin(f);
   loc_rd_ctx_t *loc_ctx = loc_read_begin(f);

   object_t *obj = NULL;
   unit_meta_t meta = {};

   char tag;
   while ((tag = read_u8(f))) {
      switch (tag) {
      case 'T':
         obj = object_read(f, lib_load_handler, ident_ctx, loc_ctx);
         if (obj == NULL) {
            // Depends on a newer version of a unit analysed in this run
            *stale = true;
            goto out_stale;
         }
         break;
      case 'M':
         lib_read_meta(f, &meta);
         break;
      case 'V':
         // Ignore it (remove after 1.12 release)
         break;
      default:
         fatal_trace("unhandled tag %c in %s", tag, tb_get(tb));
      }
   }

   loc_read_end(loc_ctx);
   ident_read_end(ident_ctx);

   uint32_t checksum;
   fbuf_close(f, &checksum);

   if (obj == NULL)
      fatal_trace("%s did not contain a HDL design unit", tb_get(tb));

   arena_set_checksum(object_arena(obj), checksum);

   if (lib_is_superseded(obj)) {
      *stale = true;
      return NULL;
   }

   return lib_put_aux(lib, obj, false, false, info.mtime, &meta);

 out_stale:
   loc_read_end(loc_ctx);
   ident_read_end(ident_ctx);
   fbuf_abandon(f);
   return NULL;
}

static lib_unit_t *lib_get_aux(lib_t lib, ident_t ident)
{
   assert(lib != NULL);

   lib_unit_t *lu = ghash_get(lib->lookup, ident);
   if (lu == &lib_unit_missing)
      return NULL;
   else if (lu != NULL)
      return lu;

   if (lib->path == NULL)   // Temporary library
      return NULL;

   assert(lib->lock_fd != -1);   // Should not be called in unit tests
   file_read_lock(lib->lock_fd);

   // Otherwise search in the filesystem if not in the cache
   bool stale = false;
   lu = lib_read_unit(lib, ident, &stale);

   file_unlock(lib->lock_fd);

   if (lu == NULL) {
      if (!stale && lib_find_in_index(lib, ident) != NULL)
         fatal("library %s corrupt: unit %s present in index but missing "
               "on disk", istr(lib->name), istr(ident));

      ghash_put(lib->lookup, ident, &lib_unit_missing);
      return NULL;
   }

   if (lu != NULL && !opt_get_int(OPT_IGNORE_TIME)) {
      bool stale = false;
      file_info_t info;
      const char *file = loc_file_str(&(lu->object->loc));
      if (get_file_info(file, &info))
         stale = (lu->mtime < info.mtime);

      if (stale) {
         diag_t *d = diag_new(DIAG_WARN, NULL);
         diag_printf(d, "design unit %s is older than its source file "
                     "%s and should be reanalysed", istr(ident), file);
         diag_hint(d, NULL, "you can use the $bold$--ignore-time$$ option "
                   "to skip this check");
         diag_emit(d);
      }
   }

   return lu;
}

static void lib_ensure_writable(lib_t lib)
{
   if (lib->readonly)
      fatal("cannot write to read-only library %s", istr(lib->name));
}

object_t *lib_get_generic(lib_t lib, ident_t ident, const unit_meta_t **meta)
{
   SCOPED_LIB_LOCK();

   lib_unit_t *lu = lib_get_aux(lib, ident);
   if (lu == NULL)
      return NULL;
   else if (lu->error)
      fatal_at(&lu->object->loc, "design unit %s was analysed with errors",
               istr(lu->name));

   if (meta != NULL) *meta = &lu->meta;
   return lu->object;
}

tree_t lib_get(lib_t lib, ident_t ident)
{
   object_t *obj = lib_get_generic(lib, ident, NULL);
   if (obj == NULL)
      return NULL;

   tree_t tree = tree_from_object(obj);
   if (tree == NULL)
      fatal_at(&obj->loc, "%s is not a VHDL design unit", istr(ident));

   return tree;
}

tree_t lib_get_allow_error(lib_t lib, ident_t ident, bool *error)
{
   SCOPED_LIB_LOCK();

   lib_unit_t *lu = lib_get_aux(lib, ident);
   if (lu != NULL) {
      *error = lu->error;

      tree_t tree = tree_from_object(lu->object);
      if (tree == NULL)
         fatal_at(&lu->object->loc, "%s is not a VHDL design unit",
                  istr(lu->name));

      return tree;
   }
   else {
      *error = false;
      return NULL;
   }
}

object_t *lib_load_handler(ident_t qual)
{
   ident_t lname = ident_until(qual, '.');
   if (lname == NULL)
      return NULL;

   lib_t lib = lib_find(lname);
   if (lib == NULL)
      return NULL;

   return lib_get_generic(lib, qual, NULL);
}

tree_t lib_get_qualified(ident_t qual)
{
   object_t *obj = lib_load_handler(qual);
   if (obj == NULL)
      return NULL;

   tree_t tree = tree_from_object(obj);
   if (tree == NULL)
      fatal_at(&obj->loc, "%s is not a VHDL design unit", istr(qual));

   return tree;
}

timestamp_t lib_get_mtime(lib_t lib, ident_t ident)
{
   SCOPED_LIB_LOCK();

   lib_unit_t *lu = ghash_get(lib->lookup, ident);
   if (lu == &lib_unit_missing)
      return 0;
   else if (lu != NULL)
      return lu->mtime;

   LOCAL_TEXT_BUF path = lib_file_path(lib, istr(ident));

   file_info_t info;
   if (get_file_info(tb_get(path), &info))
      return info.mtime;

   return 0;
}

bool lib_had_errors(lib_t lib, ident_t ident)
{
   SCOPED_LIB_LOCK();

   lib_unit_t *lu = lib_get_aux(lib, ident);
   if (lu != NULL)
      return lu->error;

   return false;
}

ident_t lib_name(lib_t lib)
{
   assert(lib != NULL);
   return lib->name;
}

static void lib_save_unit(lib_t lib, lib_unit_t *unit)
{
   LOCAL_TEXT_BUF tb = tb_new();
   lib_encode_file_name(unit->name, tb);

   if (unit->kind == T_ELAB) {
      LOCAL_TEXT_BUF mir = tb_new();
      if (lib_mir_path(lib, unit->name, mir)) {
         remove(tb_get(mir));
         lib_remove_mir_variants(tb_get(mir), 0);
      }
   }

   fbuf_t *f = lib_fbuf_open(lib, tb_get(tb), FBUF_OUT, FBUF_CS_ADLER32);
   if (f == NULL)
      fatal("failed to create %s in library %s", tb_get(tb), istr(lib->name));

   write_u8('T', f);

   ident_wr_ctx_t ident_ctx = ident_write_begin(f);
   loc_wr_ctx_t *loc_ctx = loc_write_begin(f);

   object_arena_t *arena = object_arena(unit->object);

   object_write(unit->object, f, ident_ctx, loc_ctx);

   if (unit->meta.cover_file != NULL || unit->meta.no_collapse
       || unit->meta.debug_stmts || unit->meta.black_boxes
       || unit->meta.rtl_islands || unit->meta.two_state
       || unit->meta.island_spec || unit->meta.sv_auto
       || unit->meta.no_specify || unit->meta.no_timing_checks
       || unit->meta.delay_select || unit->meta.sv_core
       || unit->meta.vhdl_engine) {
      write_u8('M', f);

      if (unit->meta.cover_file != NULL) {
         const size_t len = strlen(unit->meta.cover_file);
         fbuf_put_uint(f, len);
         write_raw(unit->meta.cover_file, len + 1, f);
      }
      else
         fbuf_put_uint(f, 0);

      fbuf_put_uint(f, unit->meta.no_collapse | (unit->meta.debug_stmts << 1)
                   | (unit->meta.black_boxes << 2)
                   | ((uint64_t)(unit->meta.rtl_islands & 3) << 3)
                   | ((uint64_t)(unit->meta.two_state & 3) << 5)
                   | ((uint64_t)unit->meta.island_spec << 7)
                   | ((uint64_t)unit->meta.sv_auto << 8)
                   | ((uint64_t)unit->meta.sv_auto_kept << 9)
                   | ((uint64_t)unit->meta.two_state_time0 << 10)
                   | ((uint64_t)unit->meta.no_specify << 11)
                   | ((uint64_t)unit->meta.no_timing_checks << 12)
                   | ((uint64_t)(unit->meta.delay_select & 3) << 13)
                   | ((uint64_t)unit->meta.sv_core << 15)
                   | ((uint64_t)(unit->meta.vhdl_engine & 3) << 16));
   }

   write_u8('\0', f);

   loc_write_end(loc_ctx);
   ident_write_end(ident_ctx);

   uint32_t checksum;
   fbuf_close(f, &checksum);

   arena_set_checksum(arena, checksum);

   assert(unit->dirty);
   unit->dirty = false;
}

void lib_save(lib_t lib)
{
   assert(lib != NULL);

   assert(lib->lock_fd != -1);   // Should not be called in unit tests
   lib_ensure_writable(lib);
   file_write_lock(lib->lock_fd);

   freeze_global_arena();

   for (lib_unit_t *lu = lib->units; lu; lu = lu->next) {
      if (lu->dirty) {
         if (lu->error)
            fatal_trace("attempting to save unit %s with errors",
                        istr(lu->name));
         else {
            arena_walk_obsolete_deps(object_arena(lu->object),
                                     lib_obsolete_cb, lu);
            lib_save_unit(lib, lu);
         }
      }
   }

   LOCAL_TEXT_BUF index_path = lib_file_path(lib, "_index");
   file_info_t info;
   if (get_file_info(tb_get(index_path), &info)) {
      if (info.mtime != lib->index_mtime || info.size != lib->index_size) {
         // Library was updated concurrently: re-read the index while we
         // have the lock
         lib_read_index(lib);
      }
   }

   int index_sz = lib_index_size(lib);

   fbuf_t *f = lib_fbuf_open(lib, "_index", FBUF_OUT, FBUF_CS_NONE);
   if (f == NULL)
      fatal_errno("failed to create library %s index", istr(lib->name));

   write_u32(INDEX_FILE_MAGIC, f);

   ident_wr_ctx_t ictx = ident_write_begin(f);

   write_u32(index_sz, f);
   for (lib_index_t *it = lib->index; it != NULL; it = it->next) {
      ident_write(it->name, ictx);
      write_u16(it->kind, f);
   }

   ident_write_end(ictx);
   fbuf_close(f, NULL);

   if (!get_file_info(tb_get(index_path), &info))
      fatal_errno("%s", tb_get(index_path));

   lib->index_mtime = info.mtime;
   lib->index_size  = info.size;

   file_unlock(lib->lock_fd);
}

void lib_walk_index(lib_t lib, lib_index_fn_t fn, void *context)
{
   assert(lib != NULL);

   lib_index_t *it;
   for (it = lib->index; it != NULL; it = it->next)
      (*fn)(lib, it->name, it->kind, context);
}

void lib_for_all(lib_walk_fn_t fn, void *ctx)
{
   for (lib_list_t *it = loaded; it != NULL; it = it->next) {
      if (!(*fn)(it->item, ctx))
         break;
   }
}

unsigned lib_index_size(lib_t lib)
{
   assert(lib != NULL);

   unsigned n = 0;
   for (lib_index_t *it = lib->index; it != NULL; it = it->next)
      n++;

   return n;
}

void lib_realpath(lib_t lib, const char *name, char *buf, size_t buflen)
{
   assert(lib != NULL);

   if (lib->path == NULL)
      checked_sprintf(buf, buflen, "." DIR_SEP "%s", name);
   else if (name)
      checked_sprintf(buf, buflen, "%s" DIR_SEP "%s", lib->path, name);
   else
      checked_sprintf(buf, buflen, "%s", lib->path);
}

typedef struct {
   char        *path;
   timestamp_t  mtime;
} mir_variant_t;

static int mir_variant_cmp(const void *a, const void *b)
{
   const mir_variant_t *va = a, *vb = b;
   if (va->mtime != vb->mtime)
      return va->mtime < vb->mtime ? -1 : 1;
   return strcmp(va->path, vb->path);
}

void lib_remove_mir_variants(const char *mir_path, unsigned keep)
{
   const char *sep = strrchr(mir_path, DIR_SEP[0]);
   if (sep == NULL)
      return;

   char *dir LOCAL = xstrndup(mir_path, sep - mir_path);
   char *prefix LOCAL = xasprintf("%s" MIR_VARIANT_SUFFIX, sep + 1);
   const size_t plen = strlen(prefix);

   DIR *d = opendir(dir);
   if (d == NULL)
      return;

   A(mir_variant_t) list = AINIT;

   struct dirent *e;
   while ((e = readdir(d))) {
      if (strncmp(e->d_name, prefix, plen) != 0)
         continue;

      mir_variant_t v = {
         .path = xasprintf("%s" DIR_SEP "%s", dir, e->d_name),
      };

      file_info_t info;
      if (get_file_info(v.path, &info))
         v.mtime = info.mtime;

      // A file left behind by a run that was killed while writing
      if (strstr(e->d_name + plen, ".tmp.") != NULL) {
         if (keep == 0)
            remove(v.path);
         free(v.path);
         continue;
      }

      APUSH(list, v);
   }

   closedir(d);

   qsort(list.items, list.count, sizeof(mir_variant_t), mir_variant_cmp);

   for (unsigned i = 0; i < list.count; i++) {
      if (list.count - i > keep)
         remove(list.items[i].path);
      free(list.items[i].path);
   }

   ACLEAR(list);
}

bool lib_mir_path(lib_t lib, ident_t elab_ident, text_buf_t *tb)
{
   assert(lib != NULL);

   if (lib->path == NULL)
      return false;

   tb_printf(tb, "%s" DIR_SEP, lib->path);
   lib_encode_file_name(elab_ident, tb);
   tb_cat(tb, ".mir");
   return true;
}
