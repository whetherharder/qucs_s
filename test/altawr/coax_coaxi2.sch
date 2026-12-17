<Qucs Schematic 26.1.1>
<Properties>
  <View=-40,-120,1040,520,1,0,0>
  <Grid=10,10,1>
  <DataSet=coax_coaxi2.dat>
  <DataDisplay=coax_coaxi2.dpl>
  <OpenDisplay=0>
  <showFrame=0>
</Properties>
<Symbol>
</Symbol>
<Components>
  <Pac P1 1 100 280 -100 -20 0 1 "1" 1 "50 Ohm" 1 "0 dBm" 0 "1 GHz" 0 "26.85" 0 "true" 0>
  <GND * 1 100 310 0 0 0 0>
  <COAX TL1 1 130 250 -26 -61 0 0 "2.29" 1 "0.022e-6" 0 "1" 0 "2.95 mm" 0 "0.9 mm" 0 "1500 mm" 1 "0" 0 "26.85" 0>
  <Pac P2 1 160 280 25 -20 0 1 "2" 1 "50 Ohm" 1 "0 dBm" 0 "1 GHz" 0 "26.85" 0 "true" 0>
  <GND * 1 160 310 0 0 0 0>
  <.SP SP1 1 500 100 0 56 0 0 "lin" 1 "1 GHz" 1 "2 GHz" 1 "21" 1 "no" 0 "1" 0 "2" 0 "no" 0 "no" 0>
</Components>
<Wires>
</Wires>
<Diagrams>
</Diagrams>
<Paintings>
  <Text 100 40 20 #000000 0 "Coax smoke: COAX translated to the COAXI2 equivalence (er=2.29, D=2.95 mm, d=0.9 mm, rho=0.022e-6, tand=0)">
  <Text 100 70 12 #000000 0 "S-parameter smoke: 50 ohm ports, 1-2 GHz, 21 points">
</Paintings>
