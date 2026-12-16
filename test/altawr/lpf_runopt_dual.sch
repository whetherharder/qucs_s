<Qucs Schematic 26.1.1>
<Properties>
  <View=-40,-120,1040,520,1,0,0>
  <Grid=10,10,1>
  <DataSet=lpf_opt.dat>
  <DataDisplay=lpf_opt.dpl>
  <OpenDisplay=0>
  <showFrame=0>
</Properties>
<Symbol>
</Symbol>
<Components>
  <Pac P1 1 100 280 -100 -20 0 1 "1" 1 "50 Ohm" 1 "0 dBm" 0 "1 GHz" 0 "26.85" 0 "true" 0>
  <GND * 1 100 310 0 0 0 0>
  <L L1 1 240 230 -31 -62 0 0 "15.53 nH" 1 "" 0 "#8n 15.53n 30n" 0>
  <C C1 1 300 280 17 -26 0 1 "12 pF" 1 "" 0 "neutral" 0 "#7p 12p 14p" 0>
  <GND * 1 300 310 0 0 0 0>
  <L L2 1 400 230 -31 -62 0 0 "31.94 nH" 1 "" 0>
  <C C2 1 500 280 17 -26 0 1 "10.34 pF" 1 "" 0 "neutral" 0>
  <GND * 1 500 310 0 0 0 0>
  <L L3 1 600 230 -31 -62 0 0 "33.26 nH" 1 "" 0>
  <C C3 1 700 280 17 -26 0 1 "9.197 pF" 1 "" 0 "neutral" 0 "" 0>
  <GND * 1 700 310 0 0 0 0>
  <L L4 1 800 230 -31 -62 0 0 "18.8 nH" 1 "" 0 "" 0>
  <Pac P2 1 900 280 25 -20 0 1 "2" 1 "50 Ohm" 1 "0 dBm" 0 "1 GHz" 0 "26.85" 0 "true" 0>
  <GND * 1 900 310 0 0 0 0>
  <.SP SP1 1 500 100 0 56 0 0 "lin" 1 "100 MHz" 1 "1000 MHz" 1 "91" 1 "no" 0 "1" 0 "2" 0 "no" 0 "no" 0>
  <.SP SP2 1 500 150 0 56 0 0 "lin" 1 "200 MHz" 1 "400 MHz" 1 "21" 1 "no" 0 "1" 0 "2" 0 "no" 0 "no" 0>
</Components>
<Wires>
  <100 230 210 230 "" 0 0 0 "">
  <100 230 100 250 "" 0 0 0 "">
  <270 230 370 230 "" 0 0 0 "">
  <300 230 300 250 "" 0 0 0 "">
  <430 230 570 230 "" 0 0 0 "">
  <500 230 500 250 "" 0 0 0 "">
  <630 230 770 230 "" 0 0 0 "">
  <700 230 700 250 "" 0 0 0 "">
  <830 230 900 230 "" 0 0 0 "">
  <900 230 900 250 "" 0 0 0 "">
</Wires>
<Diagrams>
</Diagrams>
<Paintings>
  <Text 100 40 20 #000000 0 "LPF dual-.SP variant: two S-parameter analyses (SP1 100..1000 MHz/91, SP2 200..400 MHz/21); L1 and C1 bounded">
  <Text 100 70 12 #000000 0 "L2/C2 legacy lines (no Opt pair), L3/L4/C3 empty Opt pair (not marked)">
</Paintings>
