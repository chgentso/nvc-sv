//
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

#ifndef _PROTECT_H
#define _PROTECT_H

#include "prim.h"

// IEEE 1735 protected envelope support.  Decryption needs a build with
// mbedTLS 3.x (configure --with-mbedtls); without it the functions below
// still exist so callers can report a clean "sorry" diagnostic.

// True when this build can decrypt IEEE 1735 envelopes
bool protect_available(void);

// Crypto library version for diagnostics, or NULL when not available
const char *protect_version_str(void);

// Register a key file or key directory to search for decryption keys
void protect_add_key_path(const char *path);

// Number of registered key paths and the path at index N
unsigned protect_key_path_count(void);
const char *protect_key_path(unsigned n);

// Forget all key paths and wipe any key material held in memory
void protect_cleanup(void);

#endif  // _PROTECT_H
