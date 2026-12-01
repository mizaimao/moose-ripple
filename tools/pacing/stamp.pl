#!/usr/bin/perl
# Put the host's clock on every byte a guest writes to its frame-mark port (issue 353).
#   mkfifo marks.fifo; perl stamp.pl < marks.fifo > run.marks &
#   qemu ... -chardev pipe,id=marks,path=marks.fifo  (or file,path=marks.fifo)
#            -device isa-debugcon,iobase=0xea,chardev=marks
# One line per byte: seconds since 1970 with microseconds, then the byte. Bytes that arrive in
# one read share a time: QEMU writes each one as the guest sends it, so that only happens when
# this program was kept waiting.
use strict;
use warnings;
use Time::HiRes qw(time);
$| = 0;
binmode STDIN;
my $buf;
while (my $n = sysread(STDIN, $buf, 4096)) {
    my $t = sprintf '%.6f', time;
    print "$t $_\n" for split //, $buf;
    # Flushed about ten times a second: a write per frame would cost more than the read.
    if (time - ($main::last // 0) > 0.1) { STDOUT->flush; $main::last = time; }
}
STDOUT->flush;
