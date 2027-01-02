#!/bin/sh
#                       M E D I U M . S H
# BRL-CAD
#
# Copyright (c) 2026 United States Government as represented by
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
    LOGFILE=`pwd`/medium.log
    rm -f $LOGFILE
fi
log "=== TESTING rendering of smoke ==="

for tool in rt asc2g pixdiff gencolor ; do
    if test ! -f "`ensearch $tool`" ; then
	log "Unable to find $tool, aborting"
	exit 1
    fi
done
RT="`ensearch rt`"
A2G="`ensearch asc2g`"
PIXDIFF="`ensearch pixdiff`"
GENCOLOR="`ensearch gencolor`"

# Twenty separate puffs of smoke stand between a plate and a clear pane.  The
# first twelve belong to two regions by turns, the others all to the same one.
# Both is more often than a ray may be reflected or refracted, which must not
# keep it from passing through the pane.  The density along a line through the
# middle of a puff adds up to 32/35 of its radius of 100 mm.  With this dpm, one
# half of the light gets through all of them.
#
# The flame is a puff whose values are temperatures instead, with 1800 kelvin
# in the middle.  By Planck's law it adds 25 of 255 levels of red and, being
# less hot than white, fewer of green and blue.
rm -f medium.asc medium.g
cat > medium.asc <<EOF
title {smoke above a plate}
units mm
put {puffs.s} pnts count 14 type 2 scale 0 data { {0 0 300 100} {0 0 900 100} {0 0 1500 100} {0 0 2100 100} {0 0 2700 100} {0 0 3300 100} {0 0 3900 100} {0 0 4200 100} {0 0 4500 100} {0 0 4800 100} {0 0 5100 100} {0 0 5400 100} {0 0 5700 100} {0 0 6000 100} }
put {puffs.r} comb region yes tree {l puffs.s}
attr set {puffs.r} {region} {R} {region_id} {1000} {rgb} {100/50/0} {oshader} {medium {dpm 0.379065}}
put {between.s} pnts count 6 type 2 scale 0 data { {0 0 600 100} {0 0 1200 100} {0 0 1800 100} {0 0 2400 100} {0 0 3000 100} {0 0 3600 100} }
put {between.r} comb region yes tree {l between.s}
attr set {between.r} {region} {R} {region_id} {1004} {rgb} {100/50/0} {oshader} {medium {dpm 0.379065}}
put {plate.s} arb8 V1 {-500 -500 -10} V2 {500 -500 -10} V3 {500 500 -10} V4 {-500 500 -10} V5 {-500 -500 0} V6 {500 -500 0} V7 {500 500 0} V8 {-500 500 0}
put {plate.r} comb region yes tree {l plate.s}
attr set {plate.r} {region} {R} {region_id} {1001} {rgb} {200/200/200} {oshader} {plastic {di 1 sp 0}}
put {pane.s} arb8 V1 {-500 -500 7000} V2 {500 -500 7000} V3 {500 500 7000} V4 {-500 500 7000} V5 {-500 -500 7010} V6 {500 -500 7010} V7 {500 500 7010} V8 {-500 500 7010}
put {pane.r} comb region yes tree {l pane.s}
attr set {pane.r} {region} {R} {region_id} {1005} {rgb} {255/255/255} {oshader} {plastic {tr 1 re 0 ri 1}}
put {sun.s} ell V {0 0 100000} A {10 0 0} B {0 10 0} C {0 0 10}
put {sun.r} comb region yes tree {l sun.s}
attr set {sun.r} {region} {R} {region_id} {1002} {rgb} {255/255/255} {oshader} {light {infinite 1 invisible 1}}
put {all.g} comb region no tree {u {u {l puffs.r} {l between.r}} {u {l pane.r} {u {l plate.r} {l sun.r}}}}
put {flame.s} pnts count 1 type 2 scale 0 data { {0 0 300 100} }
put {flame.r} comb region yes tree {l flame.s}
attr set {flame.r} {region} {R} {region_id} {1003} {rgb} {100/50/0} {oshader} {medium {dpm 3.586 glow density kelvin 1800}}
EOF
run $A2G medium.asc medium.g

STATUS=0

# Render an object from between the plate and the smoke, and count the pixels
# that do not have the expected color:
#   check name object "red green blue" ambient-light orientation
check ( ) {
    rm -f medium.$1.pix medium.$1.ref.pix medium.$1.diff.pix
    $GENCOLOR -s8 $3 > medium.$1.ref.pix 2>> $LOGFILE
    run $RT -s8 -C 200/200/200 -A $4 -M -o medium.$1.pix medium.g $2 <<EOF
viewsize 2;
orientation $5;
eye_pt 0 0 100;
start 0; clean;
end;
EOF
    $PIXDIFF medium.$1.pix medium.$1.ref.pix > medium.$1.diff.pix 2>> $LOGFILE
    NUMBER_WRONG=`tail -n1 "$LOGFILE" | tr , '\012' | awk '/many/ {print $1}'`
    log "medium.$1.pix $NUMBER_WRONG off by many"
    if test "X$NUMBER_WRONG" != "X0" ; then
	STATUS="`expr $STATUS + 1`"
    fi
}

# Upward, half of the background and half of the smoke's own color, in light
# that comes evenly from everywhere
check smoke all.g "150 125 100" 1 "1 0 0 0"

# Downward, half of the sunlight on the plate
check shadow all.g "100 100 100" 0 "0 0 0 1"

# Upward again, the background and the glow in front of it
check flame flame.r "225 209 201" 0 "1 0 0 0"

if test $STATUS -eq 0 ; then
    log "-> medium.sh succeeded"
else
    log "-> medium.sh FAILED, see $LOGFILE"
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
