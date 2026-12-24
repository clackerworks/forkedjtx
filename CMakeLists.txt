cmake_minimum_required(VERSION 3.16)
project(forkedjtx VERSION 0.6.0 LANGUAGES C CXX)

if (NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
  message(FATAL_ERROR "forkedjtx targets Linux only (detected: ${CMAKE_SYSTEM_NAME})")
endif ()

option(FORKEDJTX_BUILD_DECODERS "Build Fortran/C jt9 and wsprd decoder binaries" ON)

set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")

# Always build headless engine, CLI tools, and WebSocket/HTTP daemon
add_subdirectory(Engine)

# Optionally build native jt9 (FT8/FT4/JT9/JT65/Q65/FST4) and wsprd (WSPR) decoders
if (FORKEDJTX_BUILD_DECODERS)
  enable_language(Fortran)

  find_package(OpenMP)
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(FFTW3F REQUIRED IMPORTED_TARGET fftw3f)
  find_library(FFTW3F_THREADS_LIB NAMES fftw3f_threads REQUIRED)
  find_library(LIBM_LIB NAMES m REQUIRED)

  set(PROJECT_VERSION_MAJOR 0)
  set(PROJECT_VERSION_MINOR 6)
  set(PROJECT_VERSION_PATCH 0)
  set(PROJECT_VERSION_TWEAK 0)
  set(BUILD_TYPE_REVISION "forkedjtx")
  set(HAVE_HAMLIB_OLD_CACHING 0)
  set(HAVE_HAMLIB_CACHING 1)
  set(WSJT_RIG_NONE_CAN_SPLIT 0)
  set(WSJT_SHARED_RUNTIME 0)
  set(WSJT_SOFT_KEYING 0)
  set(WSJT_ENABLE_EXPERIMENTAL_FEATURES 0)
  set(WSJT_TRACE_UDP 0)
  configure_file("${CMAKE_CURRENT_SOURCE_DIR}/wsjtx_config.h.in"
                 "${CMAKE_CURRENT_BINARY_DIR}/wsjtx_config.h" @ONLY)

  # --- wsprd (WSPR-2/15 decoder, zero Qt) ---
  set(wsprd_CSRCS
    lib/wsprd/wsprd.c
    lib/wsprd/wsprsim_utils.c
    lib/wsprd/wsprd_utils.c
    lib/wsprd/fano.c
    lib/wsprd/jelinek.c
    lib/wsprd/tab.c
    lib/wsprd/nhash.c
    lib/init_random_seed.c
  )
  add_executable(wsprd ${wsprd_CSRCS} lib/indexx.f90 lib/wsprd/osdwspr.f90)
  target_compile_definitions(wsprd PRIVATE UNIX BIGSYM=1)
  target_compile_options(wsprd PRIVATE
    $<$<COMPILE_LANGUAGE:Fortran>:-fno-second-underscore -fno-f2c -Wno-conversion>
  )
  target_link_libraries(wsprd PRIVATE PkgConfig::FFTW3F ${FFTW3F_THREADS_LIB} ${LIBM_LIB})

  # --- jt9 (FT8/FT4/etc. decoder) ---
  set(wsjt_CSRCS
    lib/ftrsd/decode_rs.c
    lib/ftrsd/encode_rs.c
    lib/ftrsd/init_rs.c
    lib/ftrsd/ftrsdap.c
    lib/sgran.c
    lib/golay24_table.c
    lib/gran.c
    lib/igray.c
    lib/init_random_seed.c
    lib/ldpc32_table.c
    lib/wsprd/nhash.c
    lib/tab.c
    lib/tmoonsub.c
    lib/usleep.c
    lib/vit213.c
    lib/wisdom.c
    lib/wrapkarn.c
    lib/qra/qracodes/qra12_63_64_irr_b.c
    lib/qra/qracodes/qra13_64_64_irr_e.c
    lib/qra/q65/npfwht.c
    lib/qra/q65/pdmath.c
    lib/qra/q65/qracodes.c
    lib/qra/q65/normrnd.c
    lib/qra/q65/qra15_65_64_irr_e23.c
    lib/qra/q65/q65.c
    lib/qra/q65/q65_subs.c
    lib/superfox/qpc/dbgprintf.c
    lib/superfox/qpc/nhash2.c
    lib/superfox/qpc/np_qpc.c
    lib/superfox/qpc/np_rnd.c
    lib/superfox/qpc/qpc_fwht.c
    lib/superfox/qpc/qpc_n127k50q128.c
    lib/superfox/qpc/qpc_subs.c
  )

  set(wsjt_CXXSRCS
    Logger.cpp
    lib/crc10.cpp
    lib/crc13.cpp
    lib/crc14.cpp
  )
  set_source_files_properties(lib/crc14.cpp PROPERTIES COMPILE_FLAGS "-fpermissive")

  set(wsjt_FSRCS
    # Module sources first
    lib/types.f90
    lib/C_interface_module.f90
    lib/shmem.f90
    lib/crc.f90
    lib/fftw3mod.f90
    lib/hashing.f90
    lib/iso_c_utilities.f90
    lib/jt4.f90
    lib/jt4_decode.f90
    lib/jt65_decode.f90
    lib/jt65_mod.f90
    lib/ft8_decode.f90
    lib/ft4_decode.f90
    lib/fst4_decode.f90
    lib/get_q3list.f90
    lib/jt9_decode.f90
    lib/options.f90
    lib/packjt.f90
    lib/77bit/packjt77.f90
    lib/qra/q65/q65.f90
    lib/q65_decode.f90
    lib/readwav.f90
    lib/timer_C_wrapper.f90
    lib/timer_impl.f90
    lib/timer_module.f90
    lib/wavhdr.f90
    lib/qra/q65/q65_encoding_modules.f90
    lib/ft8/ft8_a7.f90
    lib/superfox/sfox_mod.f90
    lib/superfox/julian.f90
    lib/superfox/popen_module.f90
    lib/superfox/qpc/qpc_mod.f90

    # Non-module sources
    lib/addit.f90
    lib/afc65b.f90
    lib/afc9.f90
    lib/ana64.f90
    lib/ana932.f90
    lib/analytic.f90
    lib/astro.f90
    lib/astrosub.f90
    lib/astro0.f90
    lib/avecho.f90
    lib/averms.f90
    lib/azdist.f90
    lib/ft8/baseline.f90
    lib/ft4/ft4_baseline.f90
    lib/blanker.f90
    lib/bpdecode40.f90
    lib/bpdecode128_90.f90
    lib/ft8/bpdecode174_91.f90
    lib/baddata.f90
    lib/cablog.f90
    lib/calibrate.f90
    lib/ccf2.f90
    lib/ccf65.f90
    lib/ft8/chkcrc13a.f90
    lib/ft8/chkcrc14a.f90
    lib/chkcall.f90
    lib/chkhist.f90
    lib/chkmsg.f90
    lib/chkss2.f90
    lib/ft4/clockit.f90
    lib/ft8/compress.f90
    lib/coord.f90
    lib/db.f90
    lib/decode4.f90
    lib/decode65a.f90
    lib/decode65b.f90
    lib/decode9w.f90
    lib/ft8/decode174_91.f90
    lib/decoder.f90
    lib/deep4.f90
    lib/deg2grid.f90
    lib/degrade_snr.f90
    lib/demod64a.f90
    lib/determ.f90
    lib/downsam9.f90
    lib/echosim.f90
    lib/echo_snr.f90
    lib/encode232.f90
    lib/encode4.f90
    lib/encode_msk40.f90
    lib/encode_128_90.f90
    lib/ft8/encode174_91.f90
    lib/ft8/encode174_91_nocrc.f90
    lib/entail.f90
    lib/ephem.f90
    lib/extract.f90
    lib/extract4.f90
    lib/extractmessage77.f90
    lib/fano232.f90
    lib/fast9.f90
    lib/fast_decode.f90
    lib/fchisq.f90
    lib/fchisq0.f90
    lib/fchisq65.f90
    lib/fil3.f90
    lib/fil3c.f90
    lib/fil4.f90
    lib/fil6521.f90
    lib/filbig.f90
    lib/ft8/filt8.f90
    lib/fitcal.f90
    lib/flat1.f90
    lib/flat1a.f90
    lib/flat1b.f90
    lib/flat2.f90
    lib/flat4.f90
    lib/flat65.f90
    lib/fmtmsg.f90
    lib/foldspec9f.f90
    lib/four2a.f90
    lib/fspread_lorentz.f90
    lib/ft8/foxfilt.f90
    lib/ft8/foxgen.f90
    lib/freqcal.f90
    lib/ft8/ft8apset.f90
    lib/ft8/ft8b.f90
    lib/ft8/ft8code.f90
    lib/ft8/ft8_downsample.f90
    lib/ft8/ft8sim.f90
    lib/gen4.f90
    lib/gen65.f90
    lib/gen9.f90
    lib/genwave.f90
    lib/ft8/genft8.f90
    lib/qra/q65/genq65.f90
    lib/genmsk_128_90.f90
    lib/genmsk40.f90
    lib/ft4/ft4code.f90
    lib/ft4/genft4.f90
    lib/ft4/gen_ft4wave.f90
    lib/ft8/gen_ft8wave.f90
    lib/ft8/genft8refsig.f90
    lib/genwspr.f90
    lib/geodist.f90
    lib/ft8/get_crc14.f90
    lib/getlags.f90
    lib/getmet4.f90
    lib/ft8/get_spectrum_baseline.f90
    lib/ft2/gfsk_pulse.f90
    lib/graycode.f90
    lib/graycode65.f90
    lib/grayline.f90
    lib/grid2deg.f90
    lib/ft8/h1.f90
    lib/hash.f90
    lib/hint65.f90
    lib/hspec.f90
    lib/indexx.f90
    lib/init_random_seed.f90
    lib/interleave4.f90
    lib/interleave63.f90
    lib/interleave9.f90
    lib/inter_wspr.f90
    lib/jplsubs.f
    lib/jt9fano.f90
    lib/libration.f90
    lib/lorentzian.f90
    lib/fst4/lorentzian_fading.f90
    lib/lpf1.f90
    lib/map65_mmdec.f90
    lib/mixlpf.f90
    lib/makepings.f90
    lib/moondopjpl.f90
    lib/morse.f90
    lib/move.f90
    lib/msk40decodeframe.f90
    lib/msk144decodeframe.f90
    lib/msk40spd.f90
    lib/msk144spd.f90
    lib/msk40sync.f90
    lib/msk144sync.f90
    lib/msk40_freq_search.f90
    lib/msk144_freq_search.f90
    lib/mskrtd.f90
    lib/msk144signalquality.f90
    lib/msk144sim.f90
    lib/nuttal_window.f90
    lib/decode_msk144.f90
    lib/ft4/ft4sim.f90
    lib/ft4/ft4sim_mult.f90
    lib/ft4/ft4_downsample.f90
    lib/77bit/my_hash.f90
    lib/wsprd/osdwspr.f90
    lib/ft8/osd174_91.f90
    lib/osd128_90.f90
    lib/pctile.f90
    lib/peakdt9.f90
    lib/peakup.f90
    lib/plotsave.f90
    lib/platanh.f90
    lib/pltanh.f90
    lib/polyfit.f90
    lib/prog_args.f90
    lib/ps4.f90
    lib/qra/q65/q65_ap.f90
    lib/qra/q65/q65_loops.f90
    lib/qra/q65/q65_set_list.f90
    lib/qra/q65/q65_set_list2.f90
    lib/refspectrum.f90
    lib/savec2.f90
    lib/save_dxbase.f90
    lib/save_echo_params.f90
    lib/sec0.f90
    lib/sec_midn.f90
    lib/setup65.f90
    lib/sh65.f90
    lib/sh65snr.f90
    lib/slasubs.f
    lib/sleep_msec.f90
    lib/slope.f90
    lib/smo.f90
    lib/smo121.f90
    lib/softsym.f90
    lib/softsym9f.f90
    lib/softsym9w.f90
    lib/shell.f90
    lib/spec64.f90
    lib/spec9f.f90
    lib/stdmsg.f90
    lib/subtract65.f90
    lib/ft8/subtractft8.f90
    lib/ft4/subtractft4.f90
    lib/sun.f90
    lib/symspec.f90
    lib/symspec2.f90
    lib/symspec65.f90
    lib/sync4.f90
    lib/sync65.f90
    lib/ft4/getcandidates4.f90
    lib/ft4/get_ft4_bitmetrics.f90
    lib/ft8/sync8.f90
    lib/ft8/sync8d.f90
    lib/ft4/sync4d.f90
    lib/sync9.f90
    lib/sync9f.f90
    lib/sync9w.f90
    lib/test_snr.f90
    lib/timf2.f90
    lib/tweak1.f90
    lib/twkfreq.f90
    lib/ft8/twkfreq1.f90
    lib/twkfreq65.f90
    lib/update_recent_calls.f90
    lib/update_msk40_hasharray.f90
    lib/ft8/watterson.f90
    lib/wav11.f90
    lib/wav12.f90
    lib/xcor.f90
    lib/xcor4.f90
    lib/wqdecode.f90
    lib/wqencode.f90
    lib/wspr_downsample.f90
    lib/zplot9.f90
    lib/fst4/decode240_101.f90
    lib/fst4/decode240_74.f90
    lib/fst4/encode240_101.f90
    lib/fst4/encode240_74.f90
    lib/fst4/fst4sim.f90
    lib/fst4/gen_fst4wave.f90
    lib/fst4/genfst4.f90
    lib/fst4/get_fst4_bitmetrics.f90
    lib/fst4/get_fst4_bitmetrics2.f90
    lib/fst4/ldpcsim240_101.f90
    lib/fst4/ldpcsim240_74.f90
    lib/fst4/osd240_101.f90
    lib/fst4/osd240_74.f90
    lib/fst4/fastosd240_74.f90
    lib/fst4/get_crc24.f90
    lib/fst4/fst4_baseline.f90
    lib/77bit/hash22calc.f90
    lib/superfox/foxgen2.f90
    lib/superfox/qpc_decode2.f90
    lib/superfox/qpc_likelihoods2.f90
    lib/superfox/qpc_snr.f90
    lib/superfox/qpc_sync.f90
    lib/superfox/sfox_ana.f90
    lib/superfox/sfox_assemble.f90
    lib/superfox/sfox_demod.f90
    lib/superfox/sfox_pack.f90
    lib/superfox/sfox_remove_ft8.f90
    lib/superfox/sfox_remove_tone.f90
    lib/superfox/sfox_unpack.f90
    lib/superfox/sfox_wave.f90
    lib/superfox/sfox_wave_gfsk.f90
    lib/superfox/sfrx_sub.f90
    lib/superfox/sftx_sub.f90
    lib/superfox/twkfreq2.f90
    lib/superfox/sfox_gen_gfsk.f90
    lib/superfox/ran1.f90
    lib/superfox/sfoxsim.f90
  )

  set_source_files_properties(lib/decoder.f90 PROPERTIES COMPILE_FLAGS "-Wno-unused-dummy-argument")
  set_source_files_properties(lib/filbig.f90 PROPERTIES COMPILE_FLAGS "-Wno-aliasing")

  add_library(wsjt_cxx STATIC ${wsjt_CSRCS} ${wsjt_CXXSRCS})
  target_include_directories(wsjt_cxx PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_CURRENT_BINARY_DIR}")
  target_compile_definitions(wsjt_cxx PRIVATE UNIX BIGSYM=1)
  target_compile_options(wsjt_cxx PRIVATE -include "${CMAKE_CURRENT_BINARY_DIR}/wsjtx_config.h")
  target_link_libraries(wsjt_cxx PRIVATE ${LIBM_LIB})

  find_library(RT_LIB NAMES rt)
  add_library(fort_shm STATIC lib/shmem.cpp)
  set_target_properties(fort_shm PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
  target_include_directories(fort_shm PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
  if (RT_LIB)
    target_link_libraries(fort_shm PRIVATE ${RT_LIB})
  endif ()

  add_library(wsjt_fort STATIC ${wsjt_FSRCS})
  set_target_properties(wsjt_fort PROPERTIES Fortran_MODULE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/fortran_modules")
  file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/fortran_modules")
  target_compile_definitions(wsjt_fort PRIVATE UNIX BIGSYM=1)
  target_compile_options(wsjt_fort PRIVATE
    -fbounds-check -funroll-all-loops -fno-f2c
    -ffpe-summary=invalid,zero,overflow,underflow
    -Wall -Wno-conversion -fno-second-underscore
  )
  target_link_libraries(wsjt_fort PUBLIC PkgConfig::FFTW3F ${FFTW3F_THREADS_LIB})

  add_executable(jt9 lib/jt9.f90 lib/jt9a.f90)
  set_target_properties(jt9 PROPERTIES Fortran_MODULE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/fortran_modules")
  target_compile_options(jt9 PRIVATE
    -fbounds-check -funroll-all-loops -fno-f2c
    -ffpe-summary=invalid,zero,overflow,underflow
    -Wall -Wno-conversion -fno-second-underscore
  )
  if (OpenMP_Fortran_FOUND)
    target_link_libraries(wsjt_fort PUBLIC OpenMP::OpenMP_Fortran)
    target_link_libraries(jt9 PRIVATE OpenMP::OpenMP_Fortran)
  endif ()
  target_link_libraries(jt9 PRIVATE wsjt_fort wsjt_cxx fort_shm ${LIBM_LIB})
endif ()
