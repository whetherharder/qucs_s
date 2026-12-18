<Qucs Schematic 26.1.1>
<Properties>
  <View=-40,-120,1040,520,1,0,0>
  <Grid=10,10,1>
  <DataSet=rccoax_rlgc.dat>
  <DataDisplay=rccoax_rlgc.dpl>
  <OpenDisplay=0>
  <showFrame=0>
</Properties>
<Symbol>
</Symbol>
<Components>
  <Pac P1 1 100 280 -100 -20 0 1 "1" 1 "50 Ohm" 1 "0 dBm" 0 "1 GHz" 0 "26.85" 0 "true" 0>
  <GND * 1 100 310 0 0 0 0>
  <RCCOAX RC1 1 130 250 -26 -61 0 0 "1" 1 "1500 mm" 1 "3" 1 "0.02 mm" 0 "4.4" 0 "1" 0 "0" 0 "0.5 mm" 0 "1.1 mm" 0 "1.2 mm" 0 "0" 0 "26.85" 0>
  <Pac P2 1 160 280 25 -20 0 1 "2" 1 "50 Ohm" 1 "0 dBm" 0 "1 GHz" 0 "26.85" 0 "true" 0>
  <GND * 1 160 310 0 0 0 0>
  <.SP SP1 1 500 100 0 56 0 0 "lin" 1 "1 GHz" 1 "2 GHz" 1 "21" 1 "no" 0 "1" 0 "2" 0 "no" 0 "no" 0>
</Components>
<Wires>
</Wires>
<Diagrams>
</Diagrams>
<Paintings>
  <Text 100 40 20 #000000 0 "RCCOAX smoke: the shielded coupled-line element stays canonical read-only">
  <Text 100 70 12 #000000 0 "The core Qucs-S importer has no RCCOAX mapping yet: export fails fast; the kind enters through canonical JSON">
</Paintings>
