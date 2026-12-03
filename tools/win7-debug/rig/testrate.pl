#!/usr/bin/perl
# testrate.pl UMD-LOG: frames a second of each 3DMark03 test by the performance counter, from
# the driver's timing report (RIPPLE_UMD_TIMES=1, RIPPLE_UMD_LOG), for runs in which the
# guest's tick clock did not hold and the benchmark's own figures are wrong.
#
# A test is one device (the log says "device destroyed" at its end). Only blocks of 256 frames
# with more than 20 draw calls a frame count: the loading pictures draw fewer and run at over
# a thousand frames a second. Where the clock held, the result is within 5% of the benchmark's.
# The clock also sets how long a test runs, so a CPU test with far fewer blocks than usual
# covered only its first scenes and does not compare.
#
# Prints, per device: frames a second (blocks counted / blocks in all), tick clock share.
use strict; use warnings;
my $file = shift or die "usage: testrate.pl UMD-LOG\n";
open my $f, "<", $file or die "$file: $!\n";
my ($ms, $tick, $draws, $have, $T, $N, $all, $K, $A, $dev) = (0, 0, 0, 0, 0, 0, 0, 0, 0, 0);
sub block {
    if ($have) { $all++; $A += $ms; $K += $ms * $tick; if ($draws > 20) { $T += $ms * 256; $N += 256 } }
    $have = 0; $draws = 0;
}
while (<$f>) {
    if (/times over 256 frames: ([\d.]+) ms a frame.*moved (\d+)%/) { block(); ($ms, $tick, $have) = ($1, $2, 1) }
    elsif (/inside Draw\w*: ([\d.]+) calls/) { $draws += $1 }
    elsif (/device destroyed/) {
        block(); $dev++;
        printf "device %d: %.1f frames a second (%d of %d blocks), tick clock %.0f%%\n",
            $dev, $N * 1000 / $T, $N / 256, $all, $K / $A if $T;
        ($T, $N, $all, $K, $A) = (0, 0, 0, 0, 0);
    }
}
