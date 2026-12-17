<Qucs Schematic 26.1.99>
<Properties>
  <View=-40,-120,1040,520,1,0,0>
  <Grid=10,10,1>
  <DataSet=coax_qwt_opt.dat>
  <DataDisplay=coax_qwt_opt.dpl>
  <OpenDisplay=0>
  <showFrame=0>
</Properties>
<Symbol>
</Symbol>
<Components>
  <Pac P1 1 100 280 -100 -20 0 1 "1" 1 "50 Ohm" 1 "0 dBm" 0 "1 GHz" 0 "26.85" 0 "true" 0>
  <COAX TX1 1 250 230 -26 -20 0 0 "1" 1 "1e-12" 0 "1" 0 "100 mm" 1 "48 mm" 0 "150 mm" 1 "1e-12" 0 "26.85" 0 "" 0 "#100mm 100mm 160mm" 0>
  <R RL 1 400 230 -26 -17 0 0 "25 Ohm" 1 "26.85" 0 "0.0" 0 "0.0" 0 "26.85" 0 "european" 0>
  <Pac P2 1 520 280 25 -20 0 1 "2" 1 "50 Ohm" 1 "0 dBm" 0 "1 GHz" 0 "26.85" 0 "true" 0>
  <GND * 1 100 310 0 0 0 0>
  <GND * 1 520 310 0 0 0 0>
  <.SP SP1 1 500 100 0 56 0 0 "lin" 1 "490 MHz" 1 "510 MHz" 1 "11" 1 "no" 0 "1" 0 "2" 0 "no" 0 "no" 0>
</Components>
<Wires>
  <100 230 220 230 "" 0 0 0 "">
  <100 230 100 250 "" 0 0 0 "">
  <280 230 370 230 "" 0 0 0 "">
  <430 230 520 230 "" 0 0 0 "">
  <520 230 520 250 "" 0 0 0 "">
</Wires>
<Diagrams>
</Diagrams>
<Paintings>
  <Text 100 40 20 #000000 0 "Quarter-wave coax transformer 50 -> 75 Ohm (25 Ohm + P2): OptD marks the shield diameter D (qucsator engine)">
  <Text 100 70 12 #000000 0 "er=1, d=48 mm, L=150 mm: quarter wave at 500 MHz; zl = 59.958 ln(D/d) = 61.24 Ohm at D = 133.3 mm">
</Paintings>
