proc hex {s} { binary encode hex [encoding convertto utf-8 $s] }
set f [open $env(PIN_DUMP) w]
set n [xschem get instances]
for {set i 0} {$i < $n} {incr i} {
  set name [xschem getprop instance $i name]
  set type [xschem getprop instance $i cell::type]
  set pins [xschem instance_pins $i]
  set nm [xschem instance_nodemap $i]
  set ok [expr {[llength $nm] == 1 + 2*[llength $pins]}]
  set p 0
  foreach pin $pins {
    set c [xschem instance_pin_coord $i name $pin]
    if {$ok} { set net [lindex $nm [expr {2+2*$p}]] } else { set net "?PARSE" }
    puts $f "$i\t[hex $type]\t[hex $name]\t$p\t[hex $pin]\t[hex $net]\t[lindex $c 1]\t[lindex $c 2]"
    incr p
  }
}
close $f
