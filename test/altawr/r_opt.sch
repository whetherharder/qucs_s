<Qucs Schematic 26.1.1>
<Properties>
  <View=-40,-120,1040,520,1,0,0>
  <Grid=10,10,1>
  <DataSet=r_opt.dat>
  <DataDisplay=r_opt.dpl>
  <OpenDisplay=0>
  <showFrame=0>
</Properties>
<Symbol>
</Symbol>
<Components>
  <Pac P1 1 100 280 -100 -20 0 1 "1" 1 "50 Ohm" 1 "0 dBm" 0 "1 GHz" 0 "26.85" 0 "true" 0>
  <GND * 1 100 310 0 0 0 0>
  <R R1 1 130 250 -26 -61 0 0 "50 Ohm" 1 "26.85" 0 "0.0" 0 "0.0" 0 "26.85" 0 "european" 0 "#10 50 100" 0>
  <R R2 1 190 250 -26 -61 0 0 "50 Ohm" 1 "26.85" 0 "0.0" 0 "0.0" 0 "26.85" 0 "european" 0 "" 0>
  <R R3 1 250 250 -26 -61 0 0 "50 Ohm" 1 "26.85" 0 "0.0" 0 "0.0" 0 "26.85" 0 "european" 0>
  <Pac P2 1 280 280 25 -20 0 1 "2" 1 "50 Ohm" 1 "0 dBm" 0 "1 GHz" 0 "26.85" 0 "true" 0>
  <GND * 1 280 310 0 0 0 0>
  <.SP SP1 1 500 100 0 56 0 0 "lin" 1 "1 GHz" 1 "2 GHz" 1 "21" 1 "no" 0 "1" 0 "2" 0 "no" 0 "no" 0>
</Components>
<Wires>
</Wires>
<Diagrams>
</Diagrams>
<Paintings>
  <Text 100 40 20 #000000 0 "Resistors with AltAWR Opt marks: R1 bounded 10..100 Ohm">
  <Text 100 70 12 #000000 0 "R2 fork-saved empty Opt pair (not marked), R3 legacy line (no Opt pair)">
</Paintings>
