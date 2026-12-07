# Generate a large synthetic SDF file: gensdf.py <cells> > big.sdf
import sys
n=int(sys.argv[1])
o=sys.stdout
o.write('(DELAYFILE\n(SDFVERSION "3.0")\n(DESIGN "top")\n(DIVIDER /)\n(TIMESCALE 1ps)\n')
for i in range(n):
    o.write(f'''(CELL (CELLTYPE "LUT4")
 (INSTANCE u_{i//100}/g_{i%100}/lut)
 (DELAY (ABSOLUTE
  (IOPATH I0 O (105:120:135) (98:110:125))
  (IOPATH I1 O (105:120:135) (98:110:125))
  (IOPATH I2 O (105:120:135) (98:110:125))
  (IOPATH (posedge I3) O (105:120:135) (98:110:125))
  (COND (I0 == 1'b1) (IOPATH I1 O (11:12:13) (14:15:16)))
 ))
 (DELAY (ABSOLUTE
  (INTERCONNECT u_{i//100}/g_{(i+1)%100}/lut/O u_{i//100}/g_{i%100}/lut/I0 (10:11:12) (10:11:12))
 ))
 (TIMINGCHECK
  (SETUPHOLD D (posedge CLK) (30:35:40) (-5:-4:-3))
  (WIDTH (posedge CLK) (100:110:120))
 )
)
''')
o.write(')\n')
