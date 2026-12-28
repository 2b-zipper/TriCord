#!/usr/bin/env perl
# Builds romfs/emoji_names.txt: the words the emoji picker's search looks in.
#   one line per emoji: <codepoints in hex, '-' between, without fe0f> TAB <words, lower case, no accents>
# Sources (downloaded): GitHub gemoji (MIT: Discord-style :shortcodes:, tags, English name) and the Unicode
# CLDR French annotations (Unicode licence: French names and keywords). Only emoji TriCord has a
# picture for (romfs/twemoji17) are kept.
# Usage: perl tools/make_emoji_names.pl   (from the repo root; needs curl)
use strict;
use warnings;
use JSON::PP;
use Unicode::Normalize;

my %urls = (
    gemoji => 'https://raw.githubusercontent.com/github/gemoji/master/db/emoji.json',
    fr     => 'https://raw.githubusercontent.com/unicode-org/cldr-json/main/cldr-json/cldr-annotations-full/annotations/fr/annotations.json',
    frd    => 'https://raw.githubusercontent.com/unicode-org/cldr-json/main/cldr-json/cldr-annotations-derived-full/annotationsDerived/fr/annotations.json',
);
my %json;
for my $k (keys %urls) {
    my $text = `curl -fsSL '$urls{$k}'`;
    die "download failed: $urls{$k}\n" if $? != 0 || !length $text;
    $json{$k} = JSON::PP->new->utf8->decode($text);
}

sub key_of {
    my ($chars) = @_;
    my @cp = grep { $_ != 0xFE0F } map { ord } split //, $chars;
    return join '-', map { sprintf '%x', $_ } @cp;
}

sub fold {
    my ($s) = @_;
    $s = NFD(lc $s);
    $s =~ s/\p{Mn}//g;           # accents
    $s =~ s/[^a-z0-9_+\- ]/ /g;
    $s =~ s/\s+/ /g;
    $s =~ s/^ | $//g;
    return $s;
}

my %words;    # key -> ordered unique words
sub add {
    my ($key, @w) = @_;
    for my $w (@w) {
        my $f = fold($w);
        next unless length $f;
        push @{ $words{$key} }, $f unless grep { $_ eq $f } @{ $words{$key} || [] };
    }
}

for my $e (@{ $json{gemoji} }) {
    my $key = key_of($e->{emoji});
    add($key, @{ $e->{aliases} || [] });
    add($key, $e->{description} // '');
    add($key, @{ $e->{tags} || [] });
}
for my $src (qw(fr frd)) {
    my $a = $json{$src}{annotations}{annotations} || $json{$src}{annotationsDerived}{annotations} || {};
    for my $chars (keys %$a) {
        my $key = key_of($chars);
        add($key, @{ $a->{$chars}{tts} || [] });
        add($key, @{ $a->{$chars}{default} || [] });
    }
}

my %have;
opendir(my $d, 'romfs/twemoji17') or die "run from the repo root\n";
for (readdir $d) { $have{ key_of_file($_) } = 1 if /\.png$/; }
closedir $d;
sub key_of_file { my $f = shift; $f =~ s/\.png$//; return join '-', grep { $_ ne 'fe0f' } split /-/, $f; }

open(my $out, '>', 'romfs/emoji_names.txt') or die;
my $n = 0;
for my $key (sort keys %words) {
    next unless $have{$key};
    next if $key =~ /(^|-)1f3f[b-f](-|$)/;    # skin tones: the picker shows the plain one
    print $out "$key\t", join(' ', @{ $words{$key} }), "\n";
    $n++;
}
close $out;
print "romfs/emoji_names.txt: $n emoji\n";
