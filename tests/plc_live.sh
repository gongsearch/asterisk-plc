#!/bin/bash
# Test calls through a running Asterisk: G.722 -> A-law and A-law -> G.722, lossless and with every
# 10th packet dropped by the sender; the callee records what Asterisk sends (rec-<label>-*.bin).
# usage: plc_live.sh <label> <dir with speech.g722.bin and speech.alaw.bin>
# env: AMR_TEST_HOST, AMR_TEST_USER, AMR_TEST_CONTEXT (see asterisk-amr tests/sip_amr_test.py),
#      AMR_TOOLS (asterisk-amr's tests/ directory with sip_amr_test.py and uas.py)
# Packet files: 20 ms payloads as <u16 length><u32 index><payload>, e.g. from
#      ffmpeg -f s16le -ar 16000 -i speech.sln16 -c:a g722 -f g722 speech.g722 (160 bytes per packet)
set -u
L=$1; P=$(cd "$2" && pwd); cd "${AMR_TOOLS:?}"
H=${AMR_TEST_HOST:-127.0.0.1}; U=${AMR_TEST_USER:-amrtest}; C=${AMR_TEST_CONTEXT:-default}
# the callee is offered only its codec (pre-dial handler), so Asterisk must transcode
for c in g722 alaw; do
	asterisk -rx "dialplan add extension $c,1,Set(PJSIP_MEDIA_OFFER(audio)=$c) into plcoffer replace" >/dev/null
	asterisk -rx "dialplan add extension $c,2,Return() into plcoffer replace" >/dev/null
done
for t in "g722 speech.g722.bin pcma 0" "g722 speech.g722.bin pcma 10" "pcma speech.alaw.bin g722 0" "pcma speech.alaw.bin g722 10"; do
	set -- $t
	[ $3 = pcma ] && off=alaw || off=g722
	asterisk -rx "dialplan add extension 9996,1,Dial(PJSIP/$U/sip:uas@$H:5099,10,b(plcoffer^$off^1)) into $C replace" >/dev/null
	pkill -f "[u]as.py 5099"; while ss -uln | grep -q ":5099 "; do sleep 0.2; done
	out=$P/rec-$L-$1-$4.bin; rm -f "$out"
	timeout 30 python3 -I uas.py 5099 $3 "$out" 13 > /tmp/uas.log 2>&1 &
	uas=$!; sleep 0.5
	printf "%-6s %s -> %s drop %-2s: " $L $1 $3 $4
	timeout 40 python3 -I sip_amr_test.py 9996 $1 "$P/$2" 20 $4 | grep -oE "RTP: [0-9]+ packets, [0-9]+ sent" | tr "\n" " "
	wait $uas; grep -oE "UAS .*" /tmp/uas.log; sleep 1
done
asterisk -rx "dialplan remove extension 9996@$C" >/dev/null
asterisk -rx "dialplan remove context plcoffer" >/dev/null 2>&1 || true
