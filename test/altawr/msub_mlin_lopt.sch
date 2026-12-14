<Qucs Schematic 26.1.1>
<Properties>
  <View=-40,-120,1040,520,1,0,0>
  <Grid=10,10,1>
  <DataSet=msub_mlin_lopt.dat>
  <DataDisplay=msub_mlin_lopt.dpl>
  <OpenDisplay=0>
  <showFrame=0>
</Properties>
<Symbol>
</Symbol>
<Components>
  <Pac P1 1 100 280 -100 -20 0 1 "1" 1 "50 Ohm" 1 "0 dBm" 0 "1 GHz" 0 "26.85" 0 "true" 0>
  <GND * 1 100 310 0 0 0 0>
  <MLIN TL1 1 130 250 -26 -61 0 0 "Subst1" 0 "6 mm" 1 "5 mm" 1 "Hammerstad" 0 "Kirschning" 0 "26.85" 0 "DC" 0 "#2mm 6mm 12mm" 0 "#1mm 5mm 20mm" 0>
  <Pac P2 1 160 280 25 -20 0 1 "2" 1 "50 Ohm" 1 "0 dBm" 0 "1 GHz" 0 "26.85" 0 "true" 0>
  <GND * 1 160 310 0 0 0 0>
  <SUBST Subst1 1 400 150 -30 24 0 0 "4.4" 1 "1.5 mm" 1 "35 um" 1 "0" 0 "0.7" 0 "0.15e-6" 0>
  <.SP SP1 1 500 100 0 56 0 0 "lin" 1 "1 GHz" 1 "2 GHz" 1 "21" 1 "no" 0 "1" 0 "2" 0 "no" 0 "no" 0>
</Components>
<Wires>
</Wires>
<Diagrams>
</Diagrams>
<Paintings>
  <Text 100 40 20 #000000 0 "Microstrip with both AltAWR Opt marks: TL1 W bounded 2..12 mm, L bounded 1..20 mm">
  <Text 100 70 12 #000000 0 "SUBST + MLIN (FR-4-like substrate): Opt marks W, OptL marks L">
</Paintings>
