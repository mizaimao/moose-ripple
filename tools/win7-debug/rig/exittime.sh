#!/bin/sh
# Run on the VM host, as root; tracing is switched off again at the end. MIT licence (LICENSE
# at the repository root).
# exittime.sh SECONDS LABEL THREAD-IDS: how long the guest's processors (the threads named)
# stay out of guest mode, by what they left for, over SECONDS: from the kernel's kvm_exit to
# the next kvm_entry of the same thread, classed by the exit's reason, and by the port
# (kvm_pio) or device register (kvm_mmio) where there is one. For each class: exits a second,
# milliseconds out of guest mode in each second (all processors added), the mean and the
# longest in microseconds, and how many took over 100 microseconds. A port or register that
# QEMU serves waits for QEMU's lock while QEMU draws; that wait shows here as a long mean.
# HLT is the guest idling and is listed apart.
set -eu
T=/sys/kernel/tracing
secs=$1; label=$2; tids=$3
out=$(mktemp /tmp/exittime.XXXXXX)
old=$(sed 's/ .*//' $T/buffer_size_kb)
on=$(cat $T/tracing_on)
E="kvm_exit kvm_entry kvm_pio kvm_mmio"
echo 0 >$T/tracing_on; echo >$T/trace
echo 65536 >$T/buffer_size_kb
echo "$tids" >$T/set_event_pid
for e in $E; do echo 1 >$T/events/kvm/$e/enable; done
echo 1 >$T/tracing_on; sleep "$secs"; echo 0 >$T/tracing_on
for e in $E; do echo 0 >$T/events/kvm/$e/enable; done
cat $T/trace >"$out"; echo >$T/trace
echo >$T/set_event_pid
echo "$old" >$T/buffer_size_kb
echo "$on" >$T/tracing_on
perl -e '
my ($secs, $label) = (shift, shift); my (%open, %n, %us, %max, %long, $lost);
while (<>) {
    $lost++ if /LOST/;
    next unless /-(\d+)\s+\[\d+\]\s.*?\s(\d+\.\d+): (kvm_\w+): (.*)/;
    my ($t, $ts, $ev, $r) = ($1, $2, $3, $4);
    if ($ev eq "kvm_exit") { $open{$t} = [$ts, $r =~ /reason (\w+)/ ? $1 : "?"] }
    elsif ($ev eq "kvm_pio" && $open{$t}) { $open{$t}[1] = "port $2 $1" if $r =~ /pio_(\w+) at (0x[0-9a-f]+)/ }
    elsif ($ev eq "kvm_mmio" && $open{$t}) { $open{$t}[1] = "register $2 $1" if $r =~ /mmio (\S+) len \d+ gpa (0x[0-9a-f]+)/ }
    elsif ($ev eq "kvm_entry" && $open{$t}) {
        my ($s, $c) = @{delete $open{$t}}; my $d = ($ts - $s) * 1e6;
        $n{$c}++; $us{$c} += $d; $max{$c} = $d if $d > ($max{$c} // 0); $long{$c}++ if $d > 100;
    }
}
my ($all, $busy) = (0, 0);
for (keys %us) { $all += $us{$_}; $busy += $us{$_} unless $_ eq "HLT" }
printf "%s: out of guest mode %.1f ms a second without HLT (HLT %.1f); lost trace events %d\n",
    $label, $busy / 1000 / $secs, ($us{HLT} // 0) / 1000 / $secs, $lost // 0;
my $k = 0;
for (sort { $us{$b} <=> $us{$a} } keys %us) {
    printf "%s:   %-34s %7.0f a second, %7.2f ms a second, mean %6.1f us, longest %6.0f us, %d over 100 us\n",
        $label, $_, $n{$_} / $secs, $us{$_} / 1000 / $secs, $us{$_} / $n{$_}, $max{$_}, $long{$_} // 0;
    last if ++$k >= 14;
}' "$secs" "$label" "$out"
rm -f "$out"
