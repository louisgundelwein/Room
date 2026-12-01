# Xschem connectivity comparison (review of Room #2, #3)

Corpus: 866 public `.sch` files (`/home/louis/Code/ihp-xschem-proto/corpus/sources`, PDK copy excluded).
Reference: Xschem 3.4.7 (louisgundelwein/XSchem-roomdb `upstream-main` 78af8ac, netlister unchanged), `instance_nodemap` per pin.
ROOM: `xschem_to_room` from IHP main 6ed077e, pr2 d6b9b04, pr3 3741634; nets read back from the saved `.room`.
Same library path for both tools: schematic folder, checkout, every folder with `.sym` in the checkout, Xschem devices, sg13g2, sky130, cmos5l.

Comparison: pins grouped by Xschem net vs by ROOM net name (pins mapped to ROOM nets by term point).
Label/pin instances touching nothing are left out (joined by name only).

`run.py corpus.txt 12` runs everything, `compare.py` writes the verdicts, `results.tsv` holds them per file.
