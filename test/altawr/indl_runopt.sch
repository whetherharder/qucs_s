<Qucs Schematic 26.1.1>
<Properties>
  <View=-40,-120,1040,520,1,0,0>
  <Grid=10,10,1>
  <DataSet=indl_runopt.dat>
  <DataDisplay=indl_runopt.dpl>
  <OpenDisplay=0>
  <showFrame=0>
</Properties>
<Symbol>
</Symbol>
<Components>
  <Pac P1 1 100 280 -100 -20 0 1 "1" 1 "50 Ohm" 1 "0 dBm" 0 "1 GHz" 0 "26.85" 0 "true" 0>
  <GND * 1 100 310 0 0 0 0>
  <R R1 1 150 250 -26 -61 0 0 "25 Ohm" 1 "26.85" 0 "0.0" 0 "0.0" 0 "26.85" 0 "european" 0 "" 0>
  <L L1 1 250 250 -26 -61 0 0 "5 nH" 1 "" 0 "#1n 5n 20n" 0>
  <Pac P2 1 350 280 25 -20 0 1 "2" 1 "50 Ohm" 1 "0 dBm" 0 "1 GHz" 0 "26.85" 0 "true" 0>
  <GND * 1 350 310 0 0 0 0>
  <.SP SP1 1 500 100 0 56 0 0 "lin" 1 "100 MHz" 1 "1000 MHz" 1 "91" 1 "no" 0 "1" 0 "2" 0 "no" 0 "no" 0>
</Components>
<Wires>
  <100 250 120 250 "" 0 0 0 "">
  <180 250 220 250 "" 0 0 0 "">
  <280 250 350 250 "" 0 0 0 "">
</Wires>
<Diagrams>
</Diagrams>
<Paintings>
  <Text 100 40 20 #000000 0 "ind-l ring fixture: P1 - R1 25 Ohm (fixed) - L1 5 nH (Opt 1..20 nH) - P2">
  <Text 100 70 12 #000000 0 "Exact AWR parity with roundtrip-wide-20261214 ind-l.emp (SERIES_RL: RES 25 Ohm + IND L#1 5 20 nH)">
</Paintings>
