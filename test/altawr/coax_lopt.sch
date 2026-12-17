<Qucs Schematic 26.1.99>
<Properties>
  <View=-40,-120,1040,520,1,0,0>
  <Grid=10,10,1>
  <DataSet=coax_lopt.dat>
  <DataDisplay=coax_lopt.dpl>
  <OpenDisplay=0>
  <showFrame=0>
</Properties>
<Symbol>
</Symbol>
<Components>
  <Pac P1 1 100 280 -100 -20 0 1 "1" 1 "50 Ohm" 1 "0 dBm" 0 "1 GHz" 0 "26.85" 0 "true" 0>
  <GND * 1 100 310 0 0 0 0>
  <C C1 1 190 230 -26 -17 0 0 "1 uF" 1 "" 0 "neutral" 0 "#0.5u 1u 1.5u" 0>
  <COAX TX1 1 330 230 0 -20 0 0 "1" 1 "0.022e-6" 0 "1" 0 "80.9 mm" 0 "48 mm" 0 "106.2 mm" 1 "1e-5" 0 "26.85" 0 "#90mm 106.2mm 120mm" 0 "" 0>
  <Pac P2 1 450 280 25 -20 0 1 "2" 1 "50 Ohm" 1 "0 dBm" 0 "1 GHz" 0 "26.85" 0 "true" 0>
  <GND * 1 450 310 0 0 0 0>
  <.SP SP1 1 500 100 0 54 0 0 "lin" 1 "520 MHz" 1 "568 MHz" 1 "151" 1 "no" 0 "1" 0 "2" 0 "no" 0 "no" 0>
</Components>
<Wires>
  <100 230 160 230 "" 0 0 0 "">
  <100 230 100 250 "" 0 0 0 "">
  <220 230 300 230 "" 0 0 0 "">
  <360 230 450 230 "" 0 0 0 "">
  <450 230 450 250 "" 0 0 0 "">
</Wires>
<Diagrams>
</Diagrams>
<Paintings>
  <Text 100 40 20 #000000 0 "COAX TX1 with the AltAWR Opt marking on its length L (Opt='#90mm 106.2mm 120mm', OptD empty) and an Opt-marked series capacitor">
  <Text 100 70 12 #000000 0 "netlist regression: the Opt/OptD markings never reach the qucsator netlist; qucsator simulates the netlist (owner's probe shape: P1 - C1 - COAX - P2)">
</Paintings>
