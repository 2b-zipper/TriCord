#!/usr/bin/env perl
# Shrinks FFmpeg's libavutil/tx tables for the 3DS: power-of-two FFT tables and codelets are kept up to
# 8192 points (AAC 1024, Opus 960, Vorbis <= 8192 need no more). Unpatched, the static tables for every
# size up to 2097152, in float, double and int32, put ~16 MB in BSS: memory TriCord's images, GIFs and
# videos then lacked. Idempotent.
#   tools/patch_ffmpeg_tx.pl <ffmpeg source dir>
use strict;
use warnings;
my $f = "$ARGV[0]/libavutil/tx_template.c";
local $/;
open my $in, '<', $f or die "$f: $!\n";
my $d = <$in>;
close $in;
exit 0 if $d =~ /TRICORD_TX_PATCHED/;
my $big = qr/(?:16384|32768|65536|131072|262144|524288|1048576|2097152)/;
my $n = 0;
$n += ($d =~ s/^\s*SR_TABLE\($big\)\s*\\\n//mg);
$n += ($d =~ s/^DECL_SR_CODELET\($big,\d+,\d+\)\n//mg);
$n += ($d =~ s/^\s*&TX_NAME\(ff_tx_fft${big}_ns_def\),\n//mg);
# The table index is not bounded in FFmpeg: clamp it to the tables that exist now.
$n += ($d =~ s/(        int idx = factor_2 - 3;\n)/$1        if (idx >= (int)FF_ARRAY_ELEMS(sr_tabs_init_funcs))\n            idx = FF_ARRAY_ELEMS(sr_tabs_init_funcs) - 1;\n/);
$d = "/* TRICORD_TX_PATCHED: tables up to 8192 points (tools/patch_ffmpeg_tx.pl) */\n" . $d;
open my $out, '>', $f or die;
print $out $d;
close $out;
print "  tx tables patched ($n changes)\n";
