#!/bin/sh
#                          G Q A . S H
# BRL-CAD
#
# Copyright (c) 2010-2026 United States Government as represented by
# the U.S. Army Research Laboratory.
#
# Redistribution and use in source and binary forms, with or without
# modification, are permitted provided that the following conditions
# are met:
#
# 1. Redistributions of source code must retain the above copyright
# notice, this list of conditions and the following disclaimer.
#
# 2. Redistributions in binary form must reproduce the above
# copyright notice, this list of conditions and the following
# disclaimer in the documentation and/or other materials provided
# with the distribution.
#
# 3. The name of the author may not be used to endorse or promote
# products derived from this software without specific prior written
# permission.
#
# THIS SOFTWARE IS PROVIDED BY THE AUTHOR ``AS IS'' AND ANY EXPRESS
# OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED
# WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
# ARE DISCLAIMED. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR ANY
# DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
# DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE
# GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
# INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY,
# WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING
# NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
# SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
#
###

# Ensure /bin/sh
export PATH || (echo "This isn't sh."; sh $0 $*; kill $$)

# source common library functionality, setting ARGS, NAME_OF_THIS,
# PATH_TO_THIS, and THIS.
. "$1/regress/library.sh"

if test "x$LOGFILE" = "x" ; then
    LOGFILE=`pwd`/gqa.log
    rm -f $LOGFILE
fi
log "=== TESTING 'gqa' ==="

run_capture ( ) {
    outfile="$1"
    shift
    log "... running $@"
    "$@" > "$outfile" 2>&1
    ret=$?
    cat "$outfile" >> "$LOGFILE"
    case "x$STATUS" in
	'x'|*[!0-9]*)
	    :;;
	*)
	    if test $ret -ne 0 ; then
		STATUS="`expr $STATUS + 1`"
	    fi
	    ;;
    esac
    return $ret
}

expect_failure ( ) {
    "$@"
    test $? -ne 0
}

extract_last_number ( ) {
    label="$1"
    file="$2"
    awk -v label="$label" '
	index($0, label) {
	    val = $(NF-1)
	}
	END {
	    if (val == "") exit 1
	    print val
	}
    ' "$file"
}

extract_overlap_volume ( ) {
    pattern="$1"
    file="$2"
    awk -v pat="$pattern" '
	index($0, pat) && match($0, /volume:[^ ]+/) {
	    val = substr($0, RSTART + 7, RLENGTH - 7)
	}
	END {
	    if (val == "") exit 1
	    print val
	}
    ' "$file"
}

extract_overlap_dist ( ) {
    pattern="$1"
    file="$2"
    awk -v pat="$pattern" '
	index($0, pat) && match($0, /dist:[0-9.eE+-]+/) {
	    val = substr($0, RSTART + 5, RLENGTH - 5)
	}
	END {
	    if (val == "") exit 1
	    print val
	}
    ' "$file"
}

extract_overlap_rank ( ) {
    pattern="$1"
    file="$2"
    awk -v pat="$pattern" '
	/^list Overlaps:/ { in_ovlp = 1; rank = 0; next }
	in_ovlp {
	    if (index($0, "count:") == 0) { in_ovlp = 0; next }
	    rank++
	    if (index($0, pat)) { found = rank; exit 0 }
	}
	END {
	    if (!found) exit 1
	    print found
	}
    ' "$file"
}

assert_equal ( ) {
    expected="$1"
    actual="$2"
    desc="$3"

    if test "x$expected" = "x$actual" ; then
	log "PASS: $desc (expected=$expected actual=$actual)"
    else
	log "FAIL: $desc (expected=$expected actual=$actual)"
	STATUS="`expr $STATUS + 1`"
    fi
}

assert_close ( ) {
    expected="$1"
    actual="$2"
    tolerance="$3"
    desc="$4"

    if awk -v expected="$expected" -v actual="$actual" -v tol="$tolerance" '
	BEGIN {
	    diff = actual - expected
	    if (diff < 0) diff = -diff
	    exit(diff <= tol ? 0 : 1)
	}
    '; then
	log "PASS: $desc (expected=$expected actual=$actual tol=$tolerance)"
    else
	log "FAIL: $desc (expected=$expected actual=$actual tol=$tolerance)"
	STATUS="`expr $STATUS + 1`"
    fi
}

assert_contains ( ) {
    expected="$1"
    file="$2"
    desc="$3"

    if grep -F -q "$expected" "$file" ; then
	log "PASS: $desc"
    else
	log "FAIL: $desc"
	STATUS="`expr $STATUS + 1`"
    fi
}

MGED="`ensearch mged`"
if test ! -f "$MGED" ; then
    log "Unable to find mged, aborting"
    exit 1
fi

GQABIN="`ensearch gqa`"
if test ! -f "$GQABIN" ; then
    log "Unable to find gqa, aborting"
    exit 1
fi

rm -f density_table.txt
echo "5 1 stuff" > density_table.txt
echo "2 0.001 gas" >> density_table.txt

rm -f gqa.mged
cat > gqa.mged <<EOF
units m
bo -i u c _DENSITIES density_table.txt

in box1.s rpp 0 10 0 10 0 10
in box2.s rpp 1  9 1  9 1  9
in box3.s rpp 1 10 1  9 1  9
in box4.s rpp 0.5  9.5 0.5  5 0.5  9.5

r solid_box.r u box1.s
adjust solid_box.r GIFTmater 5
mater solid_box.r "plastic tr=0.5 di=0.5 sp=0.5" 128 128 128 0

r closed_box.r u box1.s - box2.s
adjust closed_box.r GIFTmater 5
mater closed_box.r "plastic tr=0.5 di=0.5 sp=0.5" 128 128 128 0

r open_box.r u box1.s - box3.s
mater open_box.r "plastic tr=0.5 di=0.5 sp=0.5" 128 128 128 0

r exposed_air.r u box3.s
adjust exposed_air.r air 2
mater exposed_air.r  "plastic tr=0.8 di=0.1 sp=0.1" 255 255 128 0
g exposed_air.g exposed_air.r open_box.r

r adj_air1.r u box2.s + box4.s
r adj_air2.r u box2.s - box4.s

adjust adj_air1.r air 3
adjust adj_air1.r GIFTmater 2

adjust adj_air2.r air 4
adjust adj_air2.r GIFTmater 2

mater adj_air1.r  "plastic tr=0.5 di=0.1 sp=0.1" 255 128 128  0
mater adj_air2.r  "plastic tr=0.5 di=0.1 sp=0.1" 128 128 255 0

g adj_air.g closed_box.r adj_air1.r adj_air2.r

g gap.g closed_box.r adj_air2.r

r overlap_obj.r u box3.s
adjust overlap_obj.r GIFTMater 5
g overlaps closed_box.r overlap_obj.r

g pure_air.g adj_air1.r

in mass_solid.s rpp 0 1 0 1 0 1
r mass_solid.r u mass_solid.s
adjust mass_solid.r GIFTmater 5

in mass_air.s rpp 1 2 0 1 0 1
r mass_air.r u mass_air.s
adjust mass_air.r air 2
adjust mass_air.r GIFTmater 2

g mass_air_only.g mass_air.r
g mass_air_mix.g mass_solid.r mass_air.r

in missing_density.s rpp 2 3 0 1 0 1
r missing_density.r u missing_density.s
adjust missing_density.r GIFTmater 123

in sphere.s sph 0 0 0 1
r sphere.r u sphere.s
adjust sphere.r GIFTmater 5

in ovlp_big.s rpp 1 3 1 3 1 3
r m_big_a.r u ovlp_big.s
r m_big_b.r u ovlp_big.s

in ovlp_med.s rpp 5 6 5 6 5 6
r z_med_a.r u ovlp_med.s
r z_med_b.r u ovlp_med.s

in ovlp_sliver.s rpp 0 10 8.01 8.09 8.0 8.1
r a_sliver_a.r u ovlp_sliver.s
r a_sliver_b.r u ovlp_sliver.s

g ovlp_sort.g m_big_a.r m_big_b.r z_med_a.r z_med_b.r a_sliver_a.r a_sliver_b.r

in ovlp_frame_lo.s rpp 0 0.1 0 0.1 0 0.1
in ovlp_frame_hi.s rpp 9.9 10 9.9 10 9.9 10
r ovlp_frame.r u ovlp_frame_lo.s u ovlp_frame_hi.s
in ovlp_subgrid.s rpp 1.05 1.95 1.05 1.95 1.05 1.95
r ovlp_subgrid_a.r u ovlp_subgrid.s
r ovlp_subgrid_b.r u ovlp_subgrid.s
g ovlp_refine.g ovlp_frame.r ovlp_subgrid_a.r ovlp_subgrid_b.r

q
EOF


log "... running mged to create a geometry database (gqa.g)"
rm -f gqa.g
$MGED -c gqa.g <<EOF >> $LOGFILE 2>&1
`cat gqa.mged`
EOF

GQA="$GQABIN -u m,m^3,kg -g 250mm-50mm -p gqa."
STATUS=0

#
# now that the inputs have been built, run the tests
#
# box1.s = 10x10x10     = 1000 m^3
# box2.s = 8x8x8        =  512 m^3
# box3.s = 8x8x9        =  576 m^3
# adj_air1.r = 512-256  = 256 m^3
# adj_air2.r = 512-256  = 256 m^3
# closed_box.r =1000-512= 488 m^3
# exposed_air.r         = 576 m^3
# open_box.r = 1000-576 = 424 m^3

rm -f gqa.overlaps.plot3
run $GQA -Ao gqa.g overlaps

rm -f gqa.exp_air.plot3
run $GQA -Ae gqa.g exposed_air.g

rm -f gqa.adj_air.plot3
run $GQA -Aa gqa.g adj_air.g

rm -f gqa.gaps.plot3
run $GQA -Ag gqa.g gap.g

rm -f gqa.volume.plot3
run $GQA -Av -v gqa.g closed_box.r

run $GQA -r -Aw -v gqa.g closed_box.r

rm -f gqa.volume.plot3
run $GQA -r -Avw gqa.g solid_box.r

rm -f gqa.volume.plot3
run $GQA -r -Avw gqa.g adj_air.g

rm -f gqa.overlaps.plot3
run $GQA -r -v -g 0.25m-25mm -Awo gqa.g closed_box.r

rm -f gqa.overlaps.plot3
run $GQA -g 50mm -Ao gqa.g closed_box.r

run $GQA -Am gqa.g closed_box.r

run_capture gqa.mass_air.aw.out $GQABIN -u m,m^3,kg -g 250mm-50mm -Aw gqa.g mass_air_only.g
run_capture gqa.mass_air.am.out $GQABIN -u m,m^3,kg -g 250mm-50mm -Am gqa.g mass_air_only.g
run_capture gqa.mass_mix.aw.out $GQABIN -u m,m^3,kg -g 250mm-50mm -Aw gqa.g mass_air_mix.g
run_capture gqa.mass_mix.am.out $GQABIN -u m,m^3,kg -g 250mm-50mm -Am gqa.g mass_air_mix.g
run_capture gqa.mass_mix.u0.out $GQABIN -u m,m^3,kg -g 250mm-50mm -U 0 -Aw gqa.g mass_air_mix.g
run_capture gqa.sphere_adaptive.out $GQABIN -u m,m^3,kg -q -Av -g 0.05m gqa.g sphere.r
run_capture gqa.missing_density.out expect_failure $GQABIN -u m,m^3,kg -g 250mm-50mm -f density_table.txt -Aw gqa.g missing_density.r
run_capture gqa.ovlp_vol.out $GQABIN -u m,m^3,kg -g 100mm-100mm -Ao gqa.g overlaps
run_capture gqa.ovlp_vol_cc.out $GQABIN -u cm,cc,g -g 250mm-50mm -Ao gqa.g overlaps
run_capture gqa.ovlp_vol_azel.out $GQABIN -u m,m^3,kg -a 35 -e 25 -g 100mm-100mm -Ao gqa.g overlaps
run_capture gqa.ovlp_sort_100.out $GQABIN -u m,m^3,kg -g 100mm-100mm -Ao gqa.g ovlp_sort.g
run_capture gqa.ovlp_sort_50.out $GQABIN -u m,m^3,kg -g 50mm-50mm -Ao gqa.g ovlp_sort.g
run_capture gqa.ovlp_refine.out $GQABIN -u m,m^3,kg -g 1m-0.25m -Ao gqa.g ovlp_refine.g

MASS_AIR_AW="`extract_last_number 'Average total weight:' gqa.mass_air.aw.out`"
MASS_AIR_AM="`extract_last_number 'Average total weight:' gqa.mass_air.am.out`"
MASS_MIX_AW="`extract_last_number 'Average total weight:' gqa.mass_mix.aw.out`"
MASS_MIX_AM="`extract_last_number 'Average total weight:' gqa.mass_mix.am.out`"
MASS_MIX_U0="`extract_last_number 'Average total weight:' gqa.mass_mix.u0.out`"
SPHERE_VOLUME="`extract_last_number 'Average total volume:' gqa.sphere_adaptive.out`"
OVLP_VOL_M3="`extract_overlap_volume '/overlaps/' gqa.ovlp_vol.out`"
OVLP_VOL_CC="`extract_overlap_volume '/overlaps/' gqa.ovlp_vol_cc.out`"
OVLP_VOL_AZEL="`extract_overlap_volume '/overlaps/' gqa.ovlp_vol_azel.out`"
BIG_VOL_100="`extract_overlap_volume 'm_big_' gqa.ovlp_sort_100.out`"
MED_VOL_100="`extract_overlap_volume 'z_med_' gqa.ovlp_sort_100.out`"
SLIVER_VOL_100="`extract_overlap_volume 'a_sliver_' gqa.ovlp_sort_100.out`"
SLIVER_DIST_100="`extract_overlap_dist 'a_sliver_' gqa.ovlp_sort_100.out`"
BIG_RANK_100="`extract_overlap_rank 'm_big_' gqa.ovlp_sort_100.out`"
MED_RANK_100="`extract_overlap_rank 'z_med_' gqa.ovlp_sort_100.out`"
SLIVER_RANK_100="`extract_overlap_rank 'a_sliver_' gqa.ovlp_sort_100.out`"
BIG_VOL_50="`extract_overlap_volume 'm_big_' gqa.ovlp_sort_50.out`"
MED_VOL_50="`extract_overlap_volume 'z_med_' gqa.ovlp_sort_50.out`"
SLIVER_VOL_50="`extract_overlap_volume 'a_sliver_' gqa.ovlp_sort_50.out`"
SLIVER_DIST_50="`extract_overlap_dist 'a_sliver_' gqa.ovlp_sort_50.out`"
BIG_RANK_50="`extract_overlap_rank 'm_big_' gqa.ovlp_sort_50.out`"
MED_RANK_50="`extract_overlap_rank 'z_med_' gqa.ovlp_sort_50.out`"
SLIVER_RANK_50="`extract_overlap_rank 'a_sliver_' gqa.ovlp_sort_50.out`"
REFINE_VOL="`extract_overlap_volume 'ovlp_subgrid_' gqa.ovlp_refine.out`"

assert_close 1 "$MASS_AIR_AW" 0.001 "pure modeled air weight with -Aw"
assert_close "$MASS_AIR_AW" "$MASS_AIR_AM" 0.001 "-Aw and -Am agree on pure modeled air"
assert_close 1001 "$MASS_MIX_AW" 0.001 "mixed solid+air modeled weight with -Aw"
assert_close "$MASS_MIX_AW" "$MASS_MIX_AM" 0.001 "-Aw and -Am agree on mixed modeled air"
assert_close 1000 "$MASS_MIX_U0" 0.001 "-U 0 excludes modeled air from weight"
assert_close 4.18879 "$SPHERE_VOLUME" 0.01 "adaptive sphere volume refines beyond symmetric first pass"
assert_contains "Density 123 on region /missing_density.r is not defined in the density table." gqa.missing_density.out "undefined density produces an error"
assert_close 64 "$OVLP_VOL_M3" 1.5 "overlap volume matches 1x8x8m analytic volume"
assert_close 66687500 "$OVLP_VOL_CC" 1000 "overlap volume respects volume unit conversion to cc"
assert_contains " cc" gqa.ovlp_vol_cc.out "overlap volume prints selected volume unit"
assert_close 52.6 "$OVLP_VOL_AZEL" 2.0 "oblique az/el view calculates overlap volume"
assert_close 8 "$BIG_VOL_100" 0.8 "big overlap volume at 100mm grid"
assert_close 1 "$MED_VOL_100" 0.25 "medium overlap volume at 100mm grid"
assert_close 0.08 "$SLIVER_VOL_100" 0.1 "sliver overlap volume stays small at 100mm grid"
assert_close 0.08 "$SLIVER_DIST_100" 0.01 "sliver max distance at 100mm grid misses axial ray"
assert_equal 1 "$BIG_RANK_100" "largest overlap volume ranked first at 100mm grid"
assert_equal 2 "$MED_RANK_100" "medium overlap volume ranked second at 100mm grid"
assert_equal 3 "$SLIVER_RANK_100" "sliver overlap ranked last at 100mm grid"
assert_close 8 "$BIG_VOL_50" 0.4 "big overlap volume at 50mm grid"
assert_close 1 "$MED_VOL_50" 0.15 "medium overlap volume at 50mm grid"
assert_close 0.08 "$SLIVER_VOL_50" 0.08 "sliver overlap volume stays small despite 10m grazing ray at 50mm grid"
assert_close 10 "$SLIVER_DIST_50" 0.01 "sliver max distance jumps to 10m when 50mm grid hits axial ray"
assert_equal 1 "$BIG_RANK_50" "largest overlap volume remains first at 50mm grid"
assert_equal 2 "$MED_RANK_50" "medium overlap volume remains second at 50mm grid"
assert_equal 3 "$SLIVER_RANK_50" "sliver overlap remains last despite longest dist at 50mm grid"
assert_contains "overlaps list at 1000mm is empty" gqa.ovlp_refine.out "multi-pass refinement misses overlap at coarse grid"
assert_close 0.225 "$REFINE_VOL" 0.005 "multi-pass refined overlap uses cumulative grid cell area"


if [ $STATUS = 0 ] ; then
    log "-> gqa.sh succeeded"
else
    log "-> gqa.sh FAILED, see $LOGFILE"
    cat "$LOGFILE"
fi

exit $STATUS

# Local Variables:
# mode: sh
# tab-width: 8
# sh-indentation: 4
# sh-basic-offset: 4
# indent-tabs-mode: t
# End:
# ex: shiftwidth=4 tabstop=8
