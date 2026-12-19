# The file types Video Player offers to open, and the installer files that
# register them: the Inno Setup script (Windows) and Info.plist (macOS).
#
# Used two ways:
#   - by cmake/Packaging.cmake, in a Windows or macOS build;
#   - in script mode, on any machine, so the Linux tests can check what the
#     installers will register (tests/packaging/check_file_types.py):
#       cmake -DVP_SOURCE_DIR=<checkout> -DVP_OUT_DIR=<folder> -DVP_VERSION=<version>
#             -P cmake/FileTypes.cmake
#
# The app offers itself under "Open with" (Windows) and "Open With" (Finder)
# for these types. It never makes itself the default app for any of them:
# people choose that themselves (Settings > Apps > Default apps on Windows,
# Get Info > Open with > Change All on a Mac).

# Exactly the types the Open dialog offers and folders are read for
# (src/playlist/MediaFiles.cpp: mediaExtensions(), the playlists and .cue),
# and each of them plays on both engines the app ships: the Windows build's
# libmpv and the Mac's. None more: a type is offered under "Open with" only
# once a sample of it has played on both, and a type no shipped engine plays
# is offered nowhere (none today: raw Dirac, .drc, plays since the app reads
# it at its header's rate, src/player/LocalStreams.h).
# tests/packaging/check_file_types.py keeps these lists, the dialog's and
# the record of what played in step.
#
# MIDI music (.mid .midi .kar .rmi .smf) holds notes, not sound: the app plays
# it with its own synthesizer (src/player/MidiStream.h). Tracker music
# (.mod .xm .it .s3m .mptm .stm .669 .mtm .nst .wow .stk .m15 .umx .okt .ult
# .far .ptm .digi .dbm .gdm .pt36 .st26 .ice .dsm .imf .med .psm .j2b .dmf
# .mt2 .mdl .ams .sfx .stp .dtm .plm .rtm .amf .fc .fc13 .fc14 .smod .symmod
# .sfx2 .stx .unic .gmc .tcb .etx .cba .c67 .fmt .puma .ftm .gtk .mms .fst .dsym
# .oxm)
# plays through libopenmpt on both systems.
# Playlists (.m3u .m3u8 .pls) and CUE sheets open as a playlist of what they
# name. Karaoke discs' CD+G pictures (.cdg) play with the song of their name
# beside them as their sound (src/playlist/MediaFiles.h, isKaraokePictures()).
set(VP_VIDEO_EXTENSIONS
    264 265 360 3g2 3gp 3gp2 3gpp amv asf av1 avc avi bik dav dif divx drc dv
    dvr-ms evo f4v flc fli flic flv gvi gxf h264 h265 hevc insv ismv ivf k3g m1v
    m2p m2t m2ts m2v m4v mj2 mjpeg mjpg mk3d mkv moov mov mp2v mp4 mp4v mpe mpeg mpg
    mpv mqv mts mxf nsv nut nuv obu ogm ogv ogx qt rm rmvb roq ser skm ssif svi
    tod tp trp ts tts vdr vob vp8 vp9 vro webm wm wmv wtv xvid y4m
    smk thp cpk rec 266 vvc h266
    usm lvf cdxl pdv h261 h263
    ty ty+ flm h26l
    mtv pva
    cine
    rv rvx 3gpp2 mjp2 viv vivo
    avf mpg4 lsf mpv2 axv
    mpeg1 mpeg2 mpeg4 ps mpv4 hdmov wmp vfw fxm
    rmd div m4e hdv 263 sfd
    evob webmv anx smv
    mjp mpg2 m75 jv
    dvd mv movie imx kux
    cdg
    m1s mpm mpv1 mp1v sdv lmp4 tps)
set(VP_AUDIO_EXTENSIONS
    3ga 722 a52 aa3 aac ac3 adts adx aif aifc aiff alac amr ape ast au aud avr
    awb bcstm bfstm brstm bwf caf dff dfpwm dsf dss dts dtshd eac3 ec3 f4a f4b
    flac g722 gsm iamf ircam isma latm loas m1a m2a m4a m4b m4r mka mlp mmf mp+
    mp1 mp2 mp3 mpa mpc mpga mpp msbc msf nist oga ogg oma omg opus pvf qoa ra
    rf64 rsd rso sbc sds sf shn snd sox sph spx ss2 tak thd tta vag voc w64 wav
    wave weba wma wsd wv xwm xwma
    ads at3 dtsma
    act adt rtm amf fc fc13 fc14 smod symmod
    svag vpk xvag svs genh musx mca g729 aptx aptxhd
    tun way 302 daud sdx sfx2 stx unic gmc
    8svx svx iff 16sv bw64 wve
    mac tcb etx cba c67 fmt puma ftm gtk
    rax aiffc mms fst dsym
    wvp mpega axa fap sbg oxm
    mp2a m3a mp4a
    rmj nsa fla aacp dtswav
    eb3 truehd true-hd dts-hd webma
    mpg3 ulw spdif amb str xmd
    mtaf pcm nsp adp paf
    qta cdda swa
    mid midi kar rmi smf
    mod xm it s3m mptm stm 669 mtm nst wow stk m15 umx okt ult far ptm digi dbm gdm
    pt36 st26 ice dsm imf med psm j2b dmf mt2 mdl ams sfx stp dtm plm)
set(VP_PLAYLIST_EXTENSIONS
    m3u m3u8 pls cue)

# Writes the Inno Setup script for this version to <out_file>.
function(vp_write_iss out_file source_dir version)
    set(PROJECT_VERSION "${version}")
    set(VP_ISS_FILE_TYPES "")
    foreach(ext IN LISTS VP_VIDEO_EXTENSIONS VP_AUDIO_EXTENSIONS VP_PLAYLIST_EXTENSIONS)
        # The ProgID offers itself for the type ("Open with"); the
        # Applications key and the Capabilities list it for Default apps.
        # None of these writes the type's own default value, so the app
        # that opens it on a double-click stays the same.
        string(APPEND VP_ISS_FILE_TYPES
            "Root: HKA; Subkey: \"Software\\Classes\\.${ext}\\OpenWithProgids\"; ValueType: string; ValueName: \"VideoPlayer.media\"; ValueData: \"\"; Flags: uninsdeletevalue; Tasks: openwith\n"
            "Root: HKA; Subkey: \"Software\\Classes\\Applications\\VideoPlayer.exe\\SupportedTypes\"; ValueType: string; ValueName: \".${ext}\"; ValueData: \"\"; Tasks: openwith\n"
            "Root: HKA; Subkey: \"Software\\VideoPlayer.App\\Capabilities\\FileAssociations\"; ValueType: string; ValueName: \".${ext}\"; ValueData: \"VideoPlayer.media\"; Tasks: openwith\n")
    endforeach()
    set(VP_ISS_ICON "${source_dir}/resources/icons/app/icon.ico")
    if(EXISTS "${VP_ISS_ICON}")
        set(VP_ISS_SETUP_ICON "SetupIconFile=${VP_ISS_ICON}")
    else()
        set(VP_ISS_SETUP_ICON "; (no resources/icons/app/icon.ico yet: default setup icon)")
    endif()
    configure_file("${source_dir}/packaging/windows/VideoPlayer.iss.in" "${out_file}" @ONLY)
endfunction()

# Writes Info.plist's template to <out_file>: the @VARS@ filled in, the
# ${MACOSX_BUNDLE_*} ones left for CMake to fill when it writes the bundle.
function(vp_write_info_plist out_file source_dir min_macos)
    set(VP_MIN_MACOS "${min_macos}")
    set(VP_PLIST_EXTENSIONS "")
    foreach(ext IN LISTS VP_VIDEO_EXTENSIONS VP_AUDIO_EXTENSIONS VP_PLAYLIST_EXTENSIONS)
        string(APPEND VP_PLIST_EXTENSIONS "                <string>${ext}</string>\n")
    endforeach()
    string(STRIP "${VP_PLIST_EXTENSIONS}" VP_PLIST_EXTENSIONS)
    configure_file("${source_dir}/packaging/macos/Info.plist.in" "${out_file}" @ONLY)
endfunction()

# Script mode (cmake -P): write both, for the Linux tests.
if(CMAKE_SCRIPT_MODE_FILE AND CMAKE_SCRIPT_MODE_FILE STREQUAL CMAKE_CURRENT_LIST_FILE)
    if(NOT VP_SOURCE_DIR OR NOT VP_OUT_DIR)
        message(FATAL_ERROR "Pass -DVP_SOURCE_DIR=<checkout> -DVP_OUT_DIR=<folder>")
    endif()
    if(NOT VP_VERSION)
        set(VP_VERSION "0.0.0")
    endif()
    vp_write_iss("${VP_OUT_DIR}/VideoPlayer.iss" "${VP_SOURCE_DIR}" "${VP_VERSION}")
    vp_write_info_plist("${VP_OUT_DIR}/Info.plist.in" "${VP_SOURCE_DIR}" "13.0")
endif()
