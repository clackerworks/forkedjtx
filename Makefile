# forkedjtx — zero-Qt, zero-Hamlib, zero-CMake Linux digital-mode engine & daemon
include config.mk

BUILDDIR = build
OBJDIR   = $(BUILDDIR)/obj
MODDIR   = $(BUILDDIR)/mod

ENGINE_CSRCS = \
	Engine/ini_file.c \
	Engine/engine_config.c \
	Engine/rig_controller.c \
	Engine/ft8_tx.c \
	Engine/ft8_qso.c \
	Engine/wspr_tx.c \
	Engine/forkedjtx_engine.c \
	Engine/fil4_compat.c \
	Audio/soundin.c \
	Audio/soundout.c \
	Detector/detector.c \
	lib/pocketfft/pocketfft.c \
	lib/pfft_bridge.c

ENGINE_OBJS = $(ENGINE_CSRCS:%.c=$(OBJDIR)/%.c.o)
ENGINE_LIB  = $(BUILDDIR)/libforkedjtx_engine.a
ENGINE_LIBS = $(ENGINE_LIB) $(ALSA_LIBS) $(RT_LIBS) $(PTHREAD_LIBS) $(MATH_LIBS)

WSPRD_CSRCS = \
	lib/wsprd/wsprd.c \
	lib/wsprd/wsprsim_utils.c \
	lib/wsprd/wsprd_utils.c \
	lib/wsprd/fano.c \
	lib/wsprd/jelinek.c \
	lib/wsprd/tab.c \
	lib/wsprd/nhash.c \
	lib/init_random_seed.c \
	lib/pocketfft/pocketfft.c \
	lib/pfft_bridge.c

WSPRD_FSRCS = \
	lib/indexx.f90 \
	lib/wsprd/osdwspr.f90

WSPRD_OBJS = $(WSPRD_CSRCS:%.c=$(OBJDIR)/wsprd/%.o) $(WSPRD_FSRCS:%.f90=$(OBJDIR)/wsprd/%.o)

WSJT_CSRCS = \
	lib/ftrsd/decode_rs.c \
	lib/ftrsd/encode_rs.c \
	lib/ftrsd/init_rs.c \
	lib/ftrsd/ftrsdap.c \
	lib/sgran.c \
	lib/golay24_table.c \
	lib/gran.c \
	lib/igray.c \
	lib/init_random_seed.c \
	lib/ldpc32_table.c \
	lib/wsprd/nhash.c \
	lib/tab.c \
	lib/tmoonsub.c \
	lib/usleep.c \
	lib/vit213.c \
	lib/pocketfft/pocketfft.c \
	lib/pfft_bridge.c \
	lib/wrapkarn.c \
	lib/qra/qracodes/qra12_63_64_irr_b.c \
	lib/qra/qracodes/qra13_64_64_irr_e.c \
	lib/qra/q65/npfwht.c \
	lib/qra/q65/pdmath.c \
	lib/qra/q65/qracodes.c \
	lib/qra/q65/normrnd.c \
	lib/qra/q65/qra15_65_64_irr_e23.c \
	lib/qra/q65/q65.c \
	lib/qra/q65/q65_subs.c \
	lib/superfox/qpc/dbgprintf.c \
	lib/superfox/qpc/nhash2.c \
	lib/superfox/qpc/np_qpc.c \
	lib/superfox/qpc/np_rnd.c \
	lib/superfox/qpc/qpc_fwht.c \
	lib/superfox/qpc/qpc_n127k50q128.c \
	lib/superfox/qpc/qpc_subs.c

WSJT_CRC_SRCS = \
	lib/crc.c

WSJT_FSRCS = \
	lib/types.f90 \
	lib/C_interface_module.f90 \
	lib/shmem.f90 \
	lib/crc.f90 \
	lib/hashing.f90 \
	lib/iso_c_utilities.f90 \
	lib/jt4.f90 \
	lib/jt65_mod.f90 \
	lib/get_q3list.f90 \
	lib/options.f90 \
	lib/packjt.f90 \
	lib/77bit/packjt77.f90 \
	lib/readwav.f90 \
	lib/timer_module.f90 \
	lib/wavhdr.f90 \
	lib/qra/q65/q65_encoding_modules.f90 \
	lib/ft8/ft8_a7.f90 \
	lib/superfox/sfox_mod.f90 \
	lib/superfox/julian.f90 \
	lib/superfox/popen_module.f90 \
	lib/superfox/qpc/qpc_mod.f90 \
	lib/addit.f90 \
	lib/afc65b.f90 \
	lib/afc9.f90 \
	lib/ana64.f90 \
	lib/ana932.f90 \
	lib/analytic.f90 \
	lib/astro.f90 \
	lib/astrosub.f90 \
	lib/astro0.f90 \
	lib/avecho.f90 \
	lib/averms.f90 \
	lib/azdist.f90 \
	lib/ft8/baseline.f90 \
	lib/ft4/ft4_baseline.f90 \
	lib/blanker.f90 \
	lib/bpdecode40.f90 \
	lib/bpdecode128_90.f90 \
	lib/ft8/bpdecode174_91.f90 \
	lib/baddata.f90 \
	lib/cablog.f90 \
	lib/calibrate.f90 \
	lib/ccf2.f90 \
	lib/ccf65.f90 \
	lib/ft8/chkcrc13a.f90 \
	lib/ft8/chkcrc14a.f90 \
	lib/chkcall.f90 \
	lib/chkhist.f90 \
	lib/chkmsg.f90 \
	lib/chkss2.f90 \
	lib/ft4/clockit.f90 \
	lib/ft8/compress.f90 \
	lib/coord.f90 \
	lib/db.f90 \
	lib/decode4.f90 \
	lib/decode65a.f90 \
	lib/decode65b.f90 \
	lib/decode9w.f90 \
	lib/ft8/decode174_91.f90 \
	lib/deg2grid.f90 \
	lib/degrade_snr.f90 \
	lib/demod64a.f90 \
	lib/determ.f90 \
	lib/downsam9.f90 \
	lib/echosim.f90 \
	lib/echo_snr.f90 \
	lib/encode232.f90 \
	lib/encode4.f90 \
	lib/encode_msk40.f90 \
	lib/encode_128_90.f90 \
	lib/ft8/encode174_91.f90 \
	lib/ft8/encode174_91_nocrc.f90 \
	lib/entail.f90 \
	lib/ephem.f90 \
	lib/extract4.f90 \
	lib/extractmessage77.f90 \
	lib/fano232.f90 \
	lib/fast9.f90 \
	lib/fast_decode.f90 \
	lib/fchisq.f90 \
	lib/fchisq0.f90 \
	lib/fchisq65.f90 \
	lib/fil3.f90 \
	lib/fil3c.f90 \
	lib/fil4.f90 \
	lib/fil6521.f90 \
	lib/filbig.f90 \
	lib/ft8/filt8.f90 \
	lib/fitcal.f90 \
	lib/flat1.f90 \
	lib/flat1a.f90 \
	lib/flat1b.f90 \
	lib/flat2.f90 \
	lib/flat4.f90 \
	lib/flat65.f90 \
	lib/fmtmsg.f90 \
	lib/foldspec9f.f90 \
	lib/four2a.f90 \
	lib/fspread_lorentz.f90 \
	lib/ft8/foxfilt.f90 \
	lib/ft8/foxgen.f90 \
	lib/freqcal.f90 \
	lib/ft8/ft8apset.f90 \
	lib/ft8/ft8b.f90 \
	lib/ft8/ft8code.f90 \
	lib/ft8/ft8_downsample.f90 \
	lib/ft8/ft8sim.f90 \
	lib/gen4.f90 \
	lib/gen65.f90 \
	lib/gen9.f90 \
	lib/genwave.f90 \
	lib/ft8/genft8.f90 \
	lib/qra/q65/genq65.f90 \
	lib/genmsk_128_90.f90 \
	lib/genmsk40.f90 \
	lib/ft4/ft4code.f90 \
	lib/ft4/genft4.f90 \
	lib/ft4/gen_ft4wave.f90 \
	lib/ft8/gen_ft8wave.f90 \
	lib/ft8/genft8refsig.f90 \
	lib/genwspr.f90 \
	lib/geodist.f90 \
	lib/ft8/get_crc14.f90 \
	lib/getlags.f90 \
	lib/getmet4.f90 \
	lib/ft8/get_spectrum_baseline.f90 \
	lib/ft2/gfsk_pulse.f90 \
	lib/graycode.f90 \
	lib/graycode65.f90 \
	lib/grayline.f90 \
	lib/grid2deg.f90 \
	lib/ft8/h1.f90 \
	lib/hash.f90 \
	lib/hspec.f90 \
	lib/indexx.f90 \
	lib/init_random_seed.f90 \
	lib/interleave4.f90 \
	lib/interleave63.f90 \
	lib/interleave9.f90 \
	lib/inter_wspr.f90 \
	lib/jplsubs.f \
	lib/jt9fano.f90 \
	lib/libration.f90 \
	lib/lorentzian.f90 \
	lib/fst4/lorentzian_fading.f90 \
	lib/lpf1.f90 \
	lib/mixlpf.f90 \
	lib/makepings.f90 \
	lib/moondopjpl.f90 \
	lib/morse.f90 \
	lib/move.f90 \
	lib/msk40decodeframe.f90 \
	lib/msk144decodeframe.f90 \
	lib/msk40spd.f90 \
	lib/msk144spd.f90 \
	lib/msk40sync.f90 \
	lib/msk144sync.f90 \
	lib/msk40_freq_search.f90 \
	lib/msk144_freq_search.f90 \
	lib/mskrtd.f90 \
	lib/msk144signalquality.f90 \
	lib/msk144sim.f90 \
	lib/nuttal_window.f90 \
	lib/decode_msk144.f90 \
	lib/ft4/ft4sim.f90 \
	lib/ft4/ft4sim_mult.f90 \
	lib/ft4/ft4_downsample.f90 \
	lib/77bit/my_hash.f90 \
	lib/wsprd/osdwspr.f90 \
	lib/ft8/osd174_91.f90 \
	lib/osd128_90.f90 \
	lib/pctile.f90 \
	lib/peakdt9.f90 \
	lib/peakup.f90 \
	lib/plotsave.f90 \
	lib/platanh.f90 \
	lib/pltanh.f90 \
	lib/polyfit.f90 \
	lib/prog_args.f90 \
	lib/ps4.f90 \
	lib/qra/q65/q65_ap.f90 \
	lib/qra/q65/q65_set_list.f90 \
	lib/qra/q65/q65_set_list2.f90 \
	lib/refspectrum.f90 \
	lib/savec2.f90 \
	lib/save_dxbase.f90 \
	lib/save_echo_params.f90 \
	lib/sec0.f90 \
	lib/sec_midn.f90 \
	lib/setup65.f90 \
	lib/sh65.f90 \
	lib/sh65snr.f90 \
	lib/slasubs.f \
	lib/sleep_msec.f90 \
	lib/slope.f90 \
	lib/smo.f90 \
	lib/smo121.f90 \
	lib/softsym.f90 \
	lib/softsym9f.f90 \
	lib/softsym9w.f90 \
	lib/shell.f90 \
	lib/spec64.f90 \
	lib/spec9f.f90 \
	lib/stdmsg.f90 \
	lib/subtract65.f90 \
	lib/ft8/subtractft8.f90 \
	lib/ft4/subtractft4.f90 \
	lib/sun.f90 \
	lib/symspec.f90 \
	lib/symspec2.f90 \
	lib/symspec65.f90 \
	lib/sync4.f90 \
	lib/sync65.f90 \
	lib/ft4/getcandidates4.f90 \
	lib/ft4/get_ft4_bitmetrics.f90 \
	lib/ft8/sync8.f90 \
	lib/ft8/sync8d.f90 \
	lib/ft4/sync4d.f90 \
	lib/sync9.f90 \
	lib/sync9f.f90 \
	lib/sync9w.f90 \
	lib/test_snr.f90 \
	lib/timf2.f90 \
	lib/tweak1.f90 \
	lib/twkfreq.f90 \
	lib/ft8/twkfreq1.f90 \
	lib/twkfreq65.f90 \
	lib/update_recent_calls.f90 \
	lib/update_msk40_hasharray.f90 \
	lib/ft8/watterson.f90 \
	lib/wav11.f90 \
	lib/wav12.f90 \
	lib/xcor.f90 \
	lib/xcor4.f90 \
	lib/wqdecode.f90 \
	lib/wqencode.f90 \
	lib/wspr_downsample.f90 \
	lib/zplot9.f90 \
	lib/fst4/decode240_101.f90 \
	lib/fst4/decode240_74.f90 \
	lib/fst4/encode240_101.f90 \
	lib/fst4/encode240_74.f90 \
	lib/fst4/fst4sim.f90 \
	lib/fst4/gen_fst4wave.f90 \
	lib/fst4/genfst4.f90 \
	lib/fst4/get_fst4_bitmetrics.f90 \
	lib/fst4/get_fst4_bitmetrics2.f90 \
	lib/fst4/ldpcsim240_101.f90 \
	lib/fst4/ldpcsim240_74.f90 \
	lib/fst4/osd240_101.f90 \
	lib/fst4/osd240_74.f90 \
	lib/fst4/fastosd240_74.f90 \
	lib/fst4/get_crc24.f90 \
	lib/fst4/fst4_baseline.f90 \
	lib/77bit/hash22calc.f90 \
	lib/superfox/foxgen2.f90 \
	lib/superfox/qpc_decode2.f90 \
	lib/superfox/qpc_likelihoods2.f90 \
	lib/superfox/qpc_snr.f90 \
	lib/superfox/qpc_sync.f90 \
	lib/superfox/sfox_ana.f90 \
	lib/superfox/sfox_assemble.f90 \
	lib/superfox/sfox_demod.f90 \
	lib/superfox/sfox_pack.f90 \
	lib/superfox/sfox_remove_ft8.f90 \
	lib/superfox/sfox_remove_tone.f90 \
	lib/superfox/sfox_unpack.f90 \
	lib/superfox/sfox_wave.f90 \
	lib/superfox/sfox_wave_gfsk.f90 \
	lib/superfox/sfrx_sub.f90 \
	lib/superfox/sftx_sub.f90 \
	lib/superfox/twkfreq2.f90 \
	lib/superfox/sfox_gen_gfsk.f90 \
	lib/superfox/ran1.f90 \
	lib/superfox/sfoxsim.f90 \
	lib/jt4_decode.f90 \
	lib/jt65_decode.f90 \
	lib/ft8_decode.f90 \
	lib/ft4_decode.f90 \
	lib/fst4_decode.f90 \
	lib/jt9_decode.f90 \
	lib/qra/q65/q65.f90 \
	lib/q65_decode.f90 \
	lib/timer_C_wrapper.f90 \
	lib/timer_impl.f90 \
	lib/decoder.f90 \
	lib/deep4.f90 \
	lib/extract.f90 \
	lib/hint65.f90 \
	lib/map65_mmdec.f90 \
	lib/qra/q65/q65_loops.f90

WSJT_FOBJS = $(patsubst %.f,$(OBJDIR)/%.o,$(patsubst %.f90,$(OBJDIR)/%.o,$(WSJT_FSRCS)))
WSJT_COBJS = $(WSJT_CSRCS:%.c=$(OBJDIR)/%.c.o) $(WSJT_CRC_SRCS:%.c=$(OBJDIR)/%.c.o)
JT9_OBJS   = $(OBJDIR)/lib/jt9.o $(OBJDIR)/lib/jt9a.o $(OBJDIR)/lib/shmem.c.o

ENGINE_BINS  = $(BUILDDIR)/forkedjtxd
DECODER_BINS = $(BUILDDIR)/wsprd $(BUILDDIR)/jt9 $(BUILDDIR)/ft8encode

.PHONY: all engine decoders clean install uninstall

all: engine decoders

engine: $(ENGINE_BINS)

decoders: $(DECODER_BINS)

config.h: config.def.h
	cp config.def.h config.h

# --- Pure C11 rules (.c.o never collides with Fortran .o) ---
$(OBJDIR)/lib/pocketfft/pocketfft.c.o: lib/pocketfft/pocketfft.c lib/pocketfft/pocketfft.h lib/pocketfft/pocketfft_impl.inc
	@mkdir -p $(dir $@)
	$(CC) $(CPPFLAGS) $(PFFT_CFLAGS) -c $< -o $@

$(OBJDIR)/lib/pfft_bridge.c.o: lib/pfft_bridge.c lib/pfft_bridge.h lib/pocketfft/pocketfft.h
	@mkdir -p $(dir $@)
	$(CC) $(CPPFLAGS) $(PFFT_CFLAGS) -c $< -o $@

$(OBJDIR)/lib/%.c.o: lib/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CPPFLAGS) $(LIB_CFLAGS) -c $< -o $@

$(OBJDIR)/%.c.o: %.c config.h
	@mkdir -p $(dir $@)
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $< -o $@

$(ENGINE_LIB): $(ENGINE_OBJS)
	@mkdir -p $(dir $@)
	$(AR) rcs $@ $^

$(BUILDDIR)/forkedjtxd: $(OBJDIR)/Engine/daemon_server.c.o $(OBJDIR)/Engine/forkedjtxd.c.o $(ENGINE_LIB)
	$(CC) $(OBJDIR)/Engine/daemon_server.c.o $(OBJDIR)/Engine/forkedjtxd.c.o $(ENGINE_LIBS) -o $@

# --- wsprd ---
$(OBJDIR)/wsprd/lib/pocketfft/pocketfft.o: lib/pocketfft/pocketfft.c lib/pocketfft/pocketfft.h lib/pocketfft/pocketfft_impl.inc
	@mkdir -p $(dir $@)
	$(CC) $(CPPFLAGS) $(PFFT_CFLAGS) -c $< -o $@

$(OBJDIR)/wsprd/lib/pfft_bridge.o: lib/pfft_bridge.c lib/pfft_bridge.h lib/pocketfft/pocketfft.h
	@mkdir -p $(dir $@)
	$(CC) $(CPPFLAGS) $(PFFT_CFLAGS) -c $< -o $@

$(OBJDIR)/wsprd/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CPPFLAGS) -O2 -c $< -o $@

$(OBJDIR)/wsprd/%.o: %.f90
	@mkdir -p $(dir $@) $(MODDIR)
	$(FC) $(CPPFLAGS) -O2 -fno-second-underscore -fno-f2c -Wno-conversion -J$(MODDIR) -I$(MODDIR) -Ilib -c $< -o $@

$(BUILDDIR)/wsprd: $(WSPRD_OBJS)
	@mkdir -p $(dir $@)
	$(FC) $^ $(PTHREAD_LIBS) $(MATH_LIBS) -o $@

# --- jt9 ---
$(OBJDIR)/lib/decoder.o: lib/decoder.f90
	@mkdir -p $(dir $@) $(MODDIR)
	$(FC) $(CPPFLAGS) $(FFLAGS) -Wno-unused-dummy-argument -J$(MODDIR) -I$(MODDIR) -Ilib -c $< -o $@

$(OBJDIR)/lib/filbig.o: lib/filbig.f90
	@mkdir -p $(dir $@) $(MODDIR)
	$(FC) $(CPPFLAGS) $(FFLAGS) -Wno-aliasing -J$(MODDIR) -I$(MODDIR) -Ilib -c $< -o $@

$(OBJDIR)/%.o: %.f90
	@mkdir -p $(dir $@) $(MODDIR)
	$(FC) $(CPPFLAGS) $(FFLAGS) -J$(MODDIR) -I$(MODDIR) -Ilib -c $< -o $@

$(OBJDIR)/%.o: %.f
	@mkdir -p $(dir $@) $(MODDIR)
	$(FC) $(CPPFLAGS) $(FFLAGS) -J$(MODDIR) -I$(MODDIR) -Ilib -c $< -o $@

$(BUILDDIR)/libwsjt_fort.a: $(WSJT_FOBJS)
	@mkdir -p $(dir $@)
	$(AR) rcs $@ $^

$(BUILDDIR)/libwsjt_cxx.a: $(WSJT_COBJS)
	@mkdir -p $(dir $@)
	$(AR) rcs $@ $^

$(OBJDIR)/lib/jt9.o $(OBJDIR)/lib/jt9a.o: $(BUILDDIR)/libwsjt_fort.a

$(BUILDDIR)/jt9: $(BUILDDIR)/libwsjt_fort.a $(BUILDDIR)/libwsjt_cxx.a $(JT9_OBJS)
	$(FC) -fopenmp $(JT9_OBJS) $(BUILDDIR)/libwsjt_fort.a $(BUILDDIR)/libwsjt_cxx.a \
		$(RT_LIBS) $(PTHREAD_LIBS) $(MATH_LIBS) -o $@

$(OBJDIR)/lib/ft8encode.o: lib/ft8encode.f90 $(BUILDDIR)/libwsjt_fort.a
	@mkdir -p $(dir $@) $(MODDIR)
	$(FC) $(CPPFLAGS) $(FFLAGS) -J$(MODDIR) -I$(MODDIR) -Ilib -c $< -o $@

$(BUILDDIR)/ft8encode: $(BUILDDIR)/libwsjt_fort.a $(BUILDDIR)/libwsjt_cxx.a $(OBJDIR)/lib/ft8encode.o
	$(FC) -fopenmp $(OBJDIR)/lib/ft8encode.o $(BUILDDIR)/libwsjt_fort.a $(BUILDDIR)/libwsjt_cxx.a \
		$(RT_LIBS) $(PTHREAD_LIBS) $(MATH_LIBS) -o $@

install: all
	mkdir -p $(DESTDIR)$(PREFIX)/bin
	install -m 755 $(ENGINE_BINS) $(DECODER_BINS) $(DESTDIR)$(PREFIX)/bin

uninstall:
	for b in forkedjtxd wsprd jt9 ft8encode; do \
		rm -f $(DESTDIR)$(PREFIX)/bin/$$b; \
	done

clean:
	rm -rf $(BUILDDIR)
