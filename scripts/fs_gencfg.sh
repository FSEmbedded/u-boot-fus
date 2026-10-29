#!/bin/sh
#
# fs_gencfg - Split a large mkimage cfg into several smaller cfgs
#
# Usage: ./fs_gencfg <n of images> <file to large cfg> [output dir]
#
# Example: ./fs_gencfg 8 imx93.cfg
#          ./fs_gencfg 8 imx93.cfg build/
#
# Layout of the input file:
#  - Everything before the first DATA line is the header (BOOT_FROM,
#    SOC_TYPE, ...). It is copied unchanged to every output file.
#  - The first DATA line is the INDEX entry. It is copied to EVERY output
#    file as the first image and counts towards n. The file name of the
#    INDEX is numbered like the cfg it is written to: A number in front
#    of the type part of the name (<descr>_<k>_<type>.<ext>) is replaced,
#    otherwise _<k> is inserted before the type, e.g.
#    board_info_INDEX.fs -> board_info_1_INDEX.fs in the first cfg.
#  - DATA lines of type DRAM-FW or DRAM-QB (<descr>_DRAM-FW.<ext>,
#    <descr>_DRAM-QB.<ext>), if any, are copied unchanged (no number) to
#    EVERY output file right behind the INDEX, in the order of the input
#    file. They count towards n.
#  - All remaining DATA lines are distributed in order over the output
#    files, so that each file contains at most n images (incl. INDEX,
#    DRAM-FW and DRAM-QB).
#
# Output: <original name>_<k>.<ext> (k = 1, 2, 3, ...), e.g.
#         imx93.cfg -> imx93_1.cfg, imx93_2.cfg
#         Written to [output dir] if given (created if missing), otherwise
#         to the directory of the original file.

die() {
	echo "Error: $*" >&2
	exit 1
}

usage() {
	echo "Usage: $0 <n of images> <file to large cfg>" \
	     "[output dir]" >&2
	exit 1
}

[ $# -eq 2 ] || [ $# -eq 3 ] || usage

N="$1"
CFG="$2"

case "$N" in
	''|*[!0-9]*) die "n must be a positive integer: '$N'" ;;
esac
[ "$N" -ge 2 ] || die "n must be >= 2 (INDEX + at least one image)"
[ -r "$CFG" ] || die "cannot read '$CFG'"

# Split original path into name and extension
FILE=$(basename "$CFG")
case "$FILE" in
	*.*) STEM="${FILE%.*}"; EXT=".${FILE##*.}" ;;
	*)   STEM="$FILE";      EXT="" ;;
esac

# Output directory: 3rd argument, or directory of the original file
if [ $# -eq 3 ]; then
	OUTDIR="$3"
else
	OUTDIR=$(dirname "$CFG")
fi
mkdir -p "$OUTDIR" || die "cannot create '$OUTDIR'"

PREFIX="$OUTDIR/$STEM"

awk -v n="$N" -v prefix="$PREFIX" -v ext="$EXT" '
BEGIN {
	in_hdr = 1; nh = 0; nf = 0; ni = 0; have_index = 0
	# Last "_<type>" of the INDEX file name, followed by ".<ext>"
	pat = "_[^_ \\t/]*\\.[^ \\t.]*([ \\t]|$)"
}

/^DATA[ \t]/ {
	in_hdr = 0
	if (!have_index) {
		index_line = $0
		have_index = 1
	} else if ($3 ~ /_DRAM-(FW|QB)\.[^_\/]*$/) {
		fixed[nf++] = $0
	} else {
		item[ni++] = $0
	}
	next
}

in_hdr {
	hdr[nh++] = $0
	next
}

# Comments and empty lines after the first DATA line are discarded

END {
	if (!have_index) {
		print "Error: no DATA lines found" > "/dev/stderr"
		exit 1
	}
	if (ni == 0) {
		print "Error: no images besides INDEX/DRAM-FW/DRAM-QB" \
			> "/dev/stderr"
		exit 1
	}
	cap = n - 1 - nf	# Room per file besides INDEX, DRAM-FW/QB
	if (cap < 1) {
		print "Error: n too small for INDEX + DRAM-FW/QB + 1 image" \
			> "/dev/stderr"
		exit 1
	}
	if (!match(index_line, pat)) {
		print "Error: INDEX name is not <descr>_<type>.<ext>:" \
			> "/dev/stderr"
		print index_line > "/dev/stderr"
		exit 1
	}
	# Split INDEX line in front of "_<type>"; drop an existing number
	pre = substr(index_line, 1, RSTART - 1)
	post = substr(index_line, RSTART)
	sub(/_[0-9]+$/, "", pre)

	nfiles = int((ni + cap - 1) / cap)
	for (f = 0; f < nfiles; f++) {
		out = prefix "_" (f + 1) ext
		for (i = 0; i < nh; i++)
			print hdr[i] > out
		print pre "_" (f + 1) post > out
		for (i = 0; i < nf; i++)
			print fixed[i] > out
		for (i = f * cap; i < (f + 1) * cap && i < ni; i++)
			print item[i] > out
		close(out)
		print "Created " out > "/dev/stderr"
	}
}
' "$CFG"

