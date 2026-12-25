CC      ?= cc
CFLAGS  := -std=c11 -Wall -Wextra -Werror -O2 -DBENCH_HOST \
           -I../../libbench/include -I../benchplugin/Sources -I../../codec/include
CFLAGS  += $(SAN)
TESTS   := test_prep test_bank test_home_idle test_reserve test_compact test_recovery test_writer test_pace30 test_old30 test_write_check test_bench test_convert test_codec test_audio test_huff test_fused test_unwrap test_autostart test_front test_plgring test_appletguard test_join test_stats test_textbreak test_i18n test_inputs test_srvtoken test_update test_support test_hotkey test_ledcfg test_c420h test_bmp test_shots test_config_defaults test_fmt test_voice test_beat test_logq

.PHONY: test clean asan

test: $(TESTS)
	@for t in $(TESTS); do ./$$t || exit 1; done
	@python3 test_banner.py

test_prep: test_prep.c ../../sysmod/source/parts/files.c ../../sysmod/source/write_check.h ../../sysmod/source/reserve.h ../../sysmod/source/home_idle.h
	$(CC) $(CFLAGS) -Wno-unused-parameter -Wno-unused-function -Wno-unused-variable -Wno-unused-but-set-variable -o $@ test_prep.c

test_bench: test_bench.c ../../libbench/source/bench.c ../../libbench/include/bench.h
	$(CC) $(CFLAGS) -o $@ test_bench.c ../../libbench/source/bench.c -lm

test_convert: test_convert.c ../../codec/source/convert.c ../../codec/include/convert.h
	$(CC) $(CFLAGS) -o $@ test_convert.c ../../codec/source/convert.c

test_codec: test_codec.c ../../codec/source/codec.c ../../codec/include/codec.h
	$(CC) $(CFLAGS) -o $@ test_codec.c ../../codec/source/codec.c

test_huff: test_huff.c ../../codec/source/huff.c ../../codec/include/huff.h ../../codec/source/codec.c
	$(CC) $(CFLAGS) -o $@ test_huff.c ../../codec/source/huff.c ../../codec/source/codec.c

test_fused: test_fused.c ../../codec/source/codec.c ../../codec/source/convert.c
	$(CC) $(CFLAGS) -o $@ test_fused.c ../../codec/source/codec.c ../../codec/source/convert.c

test_audio: test_audio.c ../../tools/r3dconv/audio_place.h ../../tools/r3dconv/audio_order.h ../../codec/include/r3d_format.h
	$(CC) $(CFLAGS) -D_DEFAULT_SOURCE -o $@ test_audio.c -lm

test_unwrap: test_unwrap.c ../../prep/source/unwrap.c ../../prep/source/clip.c ../../prep/source/join.c ../../prep/include/unwrap.h ../../prep/include/clip.h ../../prep/include/join.h ../../codec/include/r3d_format.h
	$(CC) $(CFLAGS) -D_DEFAULT_SOURCE -DUNWRAP_POINT_BYTES=700000u -I../../prep/include -o $@ test_unwrap.c ../../prep/source/unwrap.c ../../prep/source/clip.c ../../prep/source/join.c

test_beat: test_beat.c ../../app/source/beat_core.h
	$(CC) $(CFLAGS) -I../../app/source -o $@ test_beat.c

test_logq: test_logq.c ../../app/source/logq_core.h
	$(CC) $(CFLAGS) -I../../app/source -o $@ test_logq.c

clean:
	rm -f $(TESTS)
	rm -rf $(addsuffix .dSYM,$(TESTS))

# the same tests under AddressSanitizer + UBSan (release checklist; tests/fuzz/run.sh for the readers)
asan:
	$(MAKE) clean
	$(MAKE) test SAN="-O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined"
	$(MAKE) clean
	$(MAKE) $(TESTS)   # the plain builds back

test_autostart: test_autostart.c ../../sysmod/source/autostart.h
	$(CC) $(CFLAGS) -I../../sysmod/source -o $@ test_autostart.c

test_front: test_front.c ../../sysmod/source/front.h
	$(CC) $(CFLAGS) -I../../sysmod/source -o $@ test_front.c

test_plgring: test_plgring.c ../../sysmod/source/plgring.h
	$(CC) $(CFLAGS) -I../../sysmod/source -o $@ test_plgring.c

test_appletguard: test_appletguard.c ../../sysmod/source/appletguard.h
	$(CC) $(CFLAGS) -I../../sysmod/source -o $@ test_appletguard.c

test_join: test_join.c ../../app/source/replay_gap.h ../../prep/source/join.c ../../prep/include/join.h ../../codec/include/r3d_format.h ../../codec/include/r3d_games.h
	$(CC) $(CFLAGS) -D_DEFAULT_SOURCE -I../../prep/include -o $@ test_join.c ../../prep/source/join.c

test_stats: test_stats.c ../../app/source/stats_core.c ../../app/source/stats_core.h
	$(CC) $(CFLAGS) -I../../app/source -o $@ test_stats.c ../../app/source/stats_core.c

test_textbreak: test_textbreak.c ../../app/source/textbreak.c ../../app/source/textbreak.h
	$(CC) $(CFLAGS) -I../../app/source -o $@ test_textbreak.c ../../app/source/textbreak.c

test_i18n: test_i18n.c ../../app/source/i18n.c ../../app/source/i18n.h ../../app/source/lang/*.c
	$(CC) $(CFLAGS) -I../../app/source -o $@ test_i18n.c ../../app/source/i18n.c ../../app/source/lang/*.c

test_inputs: test_inputs.c ../../codec/source/inputs.c ../../codec/include/inputs.h ../../codec/include/r3d_format.h
	$(CC) $(CFLAGS) -o $@ test_inputs.c ../../codec/source/inputs.c -lm

test_srvtoken: test_srvtoken.c ../../app/source/srvtoken.h
	$(CC) $(CFLAGS) -I../../app/source -o $@ test_srvtoken.c

MONO := ../../third_party/monocypher
test_update: test_update.c ../../app/source/update_core.c ../../app/source/update_core.h ../../app/source/sha256.c
	$(CC) $(CFLAGS) -I../../app/source -I$(MONO) -o $@ test_update.c ../../app/source/update_core.c \
		../../app/source/sha256.c $(MONO)/monocypher.c $(MONO)/monocypher-ed25519.c

test_support: test_support.c ../../app/source/support_core.c ../../app/source/support_core.h
	$(CC) $(CFLAGS) -I../../app/source -o $@ test_support.c ../../app/source/support_core.c

test_hotkey: test_hotkey.c ../../sysmod/source/ir_watch.h ../../sysmod/source/screen_keys.h ../../app/source/hotkey_core.c ../../app/source/hotkey_core.h
	$(CC) $(CFLAGS) -I../../app/source -o $@ test_hotkey.c ../../app/source/hotkey_core.c

test_ledcfg: test_ledcfg.c ../../codec/include/ledcfg.h
	$(CC) $(CFLAGS) -o $@ test_ledcfg.c

test_c420h: test_c420h.c ../../codec/source/c420h.c ../../codec/source/codec.c ../../codec/include/codec.h
	$(CC) $(CFLAGS) -o $@ test_c420h.c ../../codec/source/c420h.c ../../codec/source/codec.c

test_bmp: test_bmp.c ../../codec/source/bmp.c ../../codec/include/bmp.h
	$(CC) $(CFLAGS) -o $@ test_bmp.c ../../codec/source/bmp.c

test_shots: test_shots.c ../../app/source/shots_core.c ../../app/source/shots_core.h
	$(CC) $(CFLAGS) -I../../app/source -o $@ test_shots.c ../../app/source/shots_core.c

test_config_defaults: test_config_defaults.c ../../codec/include/config_defaults.h ../../codec/include/rec_paths.h ../../app/source/hotkey_core.c ../../app/source/hotkey_core.h
	$(CC) $(CFLAGS) -I../../app/source -o $@ test_config_defaults.c ../../app/source/hotkey_core.c

test_fmt: test_fmt.c ../../app/source/fmt.c ../../app/source/fmt.h ../../app/source/i18n.c ../../app/source/i18n.h ../../app/source/lang/*.c
	$(CC) $(CFLAGS) -I../../app/source -o $@ test_fmt.c ../../app/source/fmt.c ../../app/source/i18n.c ../../app/source/lang/*.c

test_voice: test_voice.c ../../tools/r3dconv/voice_mix.h ../../tools/r3dconv/voice_clean.h
	$(CC) $(CFLAGS) -o $@ test_voice.c -lm

test_write_check: test_write_check.c ../../sysmod/source/write_check.h
	$(CC) $(CFLAGS) -o $@ test_write_check.c

test_old30: test_old30.c ../../sysmod/source/old30.h ../../sysmod/source/old30_trial.h
	$(CC) $(CFLAGS) -o $@ test_old30.c

test_pace30: test_pace30.c ../../sysmod/source/pace30.h ../../sysmod/source/pace30_idle.h ../../sysmod/source/pace30_trial.h
	$(CC) $(CFLAGS) -o $@ test_pace30.c

test_bank: test_bank.c ../../sysmod/source/parts/bank.c ../../sysmod/source/reserve.h
	$(CC) $(CFLAGS) -o $@ test_bank.c

test_compact: test_compact.c ../../sysmod/source/rc218.h ../../sysmod/source/rc217.h ../../sysmod/source/rc216.h ../../sysmod/source/rc215.h ../../sysmod/source/guard214.h ../../sysmod/source/map_delta.h ../../codec/include/r3d_format.h ../../sysmod/source/map_pace.h ../../sysmod/source/compact.h ../../sysmod/source/plgring.h ../../codec/source/codec.c ../../codec/include/codec.h
	$(CC) $(CFLAGS) -o $@ test_compact.c ../../codec/source/codec.c

test_recovery: test_recovery.c ../../sysmod/source/parts/recovery.c ../../sysmod/source/write_check.h
	$(CC) $(CFLAGS) -o $@ test_recovery.c

test_writer: test_writer.c ../../sysmod/source/parts/writer.c ../../sysmod/source/pace30.h ../../sysmod/source/write_check.h
	$(CC) $(CFLAGS) -o $@ test_writer.c

test_home_idle: test_home_idle.c ../../sysmod/source/home_idle.h ../../sysmod/source/parts/home_idle.c
	$(CC) $(CFLAGS) -o $@ test_home_idle.c

test_reserve: test_reserve.c ../../sysmod/source/reserve.h ../../sysmod/source/parts/reserve.c
	$(CC) $(CFLAGS) -o $@ test_reserve.c
