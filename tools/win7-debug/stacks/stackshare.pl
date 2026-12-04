#!/usr/bin/perl
# stackshare.pl FILE [FROM TO]: classes of the main thread's stack per sample (HH:MM:SS window optional)
# MIT licence (LICENSE at the repository root).
use strict; my ($f, $from, $to) = @ARGV; open my $h, '<', $f or die;
my (@s, $cur);
while (<$h>) {
    if (/^SAMPLE (\S+)/) { $cur = { t => $1, fr => [], ticks => {} }; push @s, $cur; next }
    next unless $cur;
    if (/^TICKS (.+) (\d+)$/) { $cur->{ticks}{$1} = $2; next }
    if (/^#\d+\s+(?:0x[0-9a-f]+ in )?(\S+)/) { push @{$cur->{fr}}, $1 }
}
my @w = grep { (!$from || $_->{t} ge $from) && (!$to || $_->{t} le $to) } @s;
my (%c, %leaf, $n);
for my $x (@w) {
    my @fr = @{$x->{fr}}; next unless @fr; $n++;
    my $j = join ' ', @fr; my $k;
    if ($j =~ /egl_fb_read/) { $k = 'display: read the frame back (egl_fb_read)' }
    elsif ($j =~ /egl_scanout_flush|qemu_console_gl_update|dpy_gl/) { $k = 'display: other flush work' }
    elsif ($j =~ /virgl_renderer_submit_cmd|vrend_decode|vrend_renderer_submit/) {
        my ($v) = grep { /^vrend_(?!decode_ctx_submit|decode_block)/ } @fr;
        my ($d) = grep { /^vrend_decode_/ } @fr;
        $k = 'commands: ' . ($v || $d || 'decode');
    }
    elsif ($j =~ /virgl_renderer_transfer|vrend_renderer_transfer|virgl_renderer_resource/) { my ($v) = grep { /^v(rend|irgl)_renderer_/ } @fr; $k = "transfers/resources: $v" }
    elsif ($j =~ /virgl_renderer_poll|vrend_renderer_check_fences|fence/) { $k = 'fences' }
    elsif ($j =~ /virtio_gpu/) { my ($v) = grep { /^virtio_gpu|^virgl_/ } @fr; $k = "virtio-gpu other: $v" }
    elsif ($fr[0] =~ /ppoll|poll|__syscall_cancel_arch/ && $j =~ /main_loop_wait|os_host_main_loop_wait|qemu_poll_ns/) { $k = 'idle (waiting in the main loop)' }
    elsif ($j =~ /bql_lock|qemu_mutex_lock/) { $k = 'waiting for the lock' }
    else { $k = 'other: ' . join('<', @fr[0 .. ($#fr < 3 ? $#fr : 3)]) }
    $c{$k}++; $leaf{$fr[0]}++;
}
printf "%d samples %s to %s\n", $n, $w[0]{t}, $w[-1]{t};
printf "%5.1f%%  %s\n", 100 * $c{$_} / $n, $_ for sort { $c{$b} <=> $c{$a} } keys %c;
my ($a, $b) = ($w[0]{ticks}, $w[-1]{ticks}); my %d; my $tot = 0;
for (keys %$b) { my $x = $b->{$_} - ($a->{$_} || 0); $d{$_} = $x if $x > 0 }
my ($h1, $m1, $s1) = split /:/, $w[0]{t}; my ($h2, $m2, $s2) = split /:/, $w[-1]{t};
my $sec = ($h2 - $h1) * 3600 + ($m2 - $m1) * 60 + ($s2 - $s1);
printf "thread %-18s %5.1f%% of one processor\n", $_, $d{$_} / $sec for (sort { $d{$b} <=> $d{$a} } keys %d)[0 .. 7];
