find_package(Qt6 REQUIRED COMPONENTS Test)

set(FKS_TEST_MEDIA_DIR "$ENV{HOME}/Music/Frankies-Karaoke-Studio" CACHE PATH
    "External karaoke test media directory (never copied into the repository)")

function(fks_add_test name)
    cmake_parse_arguments(ARG "" "" "LIBS;ENV" ${ARGN})
    add_executable(${name} ${name}.cpp CdgTestData.h TestMedia.h BusTestPlayer.h)
    target_link_libraries(${name} PRIVATE ${ARG_LIBS} Qt6::Test)
    if(MSVC)
        target_compile_options(${name} PRIVATE /utf-8)
    endif()
    add_test(NAME ${name} COMMAND ${name})
    if(WIN32)
        set_tests_properties(${name} PROPERTIES
            ENVIRONMENT_MODIFICATION
            "PATH=path_list_prepend:${GSTREAMER_ROOT}/bin;PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
    endif()
    if(ARG_ENV)
        set_tests_properties(${name} PROPERTIES ENVIRONMENT "${ARG_ENV}")
    endif()
endfunction()

fks_add_test(tst_cdgdecoder LIBS fks_cdg)
fks_add_test(tst_cdgencoder LIBS fks_cdg)
fks_add_test(tst_modernlyrics LIBS fks_lyrics ENV "QT_QPA_PLATFORM=offscreen")
fks_add_test(tst_songmaker LIBS fks_maker ENV "QT_QPA_PLATFORM=offscreen")
fks_add_test(tst_musicaltiming LIBS fks_maker ENV "QT_QPA_PLATFORM=offscreen")
fks_add_test(tst_reviewflags LIBS fks_maker ENV "QT_QPA_PLATFORM=offscreen")
fks_add_test(tst_wordtiming LIBS fks_maker ENV "QT_QPA_PLATFORM=offscreen")
fks_add_test(tst_voicetiming LIBS fks_maker)
target_compile_definitions(tst_songmaker PRIVATE FKS_MAKER_TEST_DATA="${CMAKE_CURRENT_SOURCE_DIR}/data/maker")
fks_add_test(tst_songmakerexport LIBS fks_core fks_maker ENV "QT_QPA_PLATFORM=offscreen")
target_compile_definitions(tst_songmakerexport PRIVATE FKS_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
add_executable(fks-fake-engine fks-fake-engine.cpp)
fks_add_test(tst_songmakerengine LIBS fks_maker)
add_dependencies(tst_songmakerengine fks-fake-engine)
target_compile_definitions(tst_songmakerengine PRIVATE FKS_FAKE_ENGINE="$<TARGET_FILE:fks-fake-engine>"
                           FKS_MAKE_SONG="$<TARGET_FILE:fks-make-song>")
add_dependencies(tst_songmakerengine fks-make-song)
# MP3 decoders start one at a time (src/GstMp3Startup.h): stress and identity checks.
fks_add_test(tst_mp3startup LIBS fks_maker)
set_tests_properties(tst_mp3startup PROPERTIES TIMEOUT 300)
fks_add_test(tst_songmakerdialog LIBS fks_core ENV "QT_QPA_PLATFORM=offscreen;FKS_MAKER_AUDIO_SINK=fakesink")
fks_add_test(tst_songeditor LIBS fks_core fks_maker ENV "QT_QPA_PLATFORM=offscreen;FKS_MAKER_AUDIO_SINK=fakesink")
add_dependencies(tst_songmakerdialog fks-fake-engine)
target_compile_definitions(tst_songmakerdialog PRIVATE FKS_FAKE_ENGINE="$<TARGET_FILE:fks-fake-engine>")
fks_add_test(tst_libraryparsing LIBS fks_library)
fks_add_test(tst_catalogue LIBS fks_library)
fks_add_test(tst_metadatafoundation LIBS fks_library)
fks_add_test(tst_metadataidentification LIBS fks_library)
fks_add_test(tst_songpair LIBS fks_core)
fks_add_test(tst_songsettings LIBS fks_core)
fks_add_test(tst_karaokeplayer LIBS fks_core ENV "FKS_TEST_MEDIA_DIR=${FKS_TEST_MEDIA_DIR}")
fks_add_test(tst_mainwindow LIBS fks_core ENV "QT_QPA_PLATFORM=offscreen")
fks_add_test(tst_libraryview LIBS fks_core ENV "QT_QPA_PLATFORM=offscreen")
fks_add_test(tst_musicfolders LIBS fks_core ENV "QT_QPA_PLATFORM=offscreen")
fks_add_test(tst_playlists LIBS fks_playlist fks_library)
fks_add_test(tst_windowspaths LIBS fks_playlist fks_library)
fks_add_test(tst_playlistplayback LIBS fks_core)
fks_add_test(tst_playlistview LIBS fks_core ENV "QT_QPA_PLATFORM=offscreen")
fks_add_test(tst_metadatareview LIBS fks_core ENV "QT_QPA_PLATFORM=offscreen")
fks_add_test(tst_librarysort LIBS fks_core ENV "QT_QPA_PLATFORM=offscreen")
fks_add_test(tst_settings LIBS fks_core ENV "QT_QPA_PLATFORM=offscreen")
fks_add_test(tst_splash LIBS fks_core ENV "QT_QPA_PLATFORM=offscreen")
fks_add_test(tst_songkeys LIBS fks_core ENV "QT_QPA_PLATFORM=offscreen")
fks_add_test(tst_songcontrols LIBS fks_core ENV "QT_QPA_PLATFORM=offscreen")
fks_add_test(tst_librarycontention LIBS fks_core)
fks_add_test(tst_autoplayend LIBS fks_core ENV "QT_QPA_PLATFORM=offscreen")

# Synthetic songs for trying an installation (packaged with Windows builds).
add_executable(fks-make-test-songs fks-make-test-songs.cpp CdgTestData.h)
target_link_libraries(fks-make-test-songs PRIVATE Qt6::Core GStreamer::GStreamer)
if(MSVC)
    target_compile_options(fks-make-test-songs PRIVATE /utf-8)
endif()

# Timings of plain computing and SQLite work, to compare machines.
add_executable(fks-bench fks-bench.cpp)
target_link_libraries(fks-bench PRIVATE Qt6::Core Qt6::Sql)

# Closing while the library scanner is busy; the helper runs the program's
# closing sequence in a process of its own.
add_executable(tst_shutdown_helper tst_shutdown_helper.cpp)
target_link_libraries(tst_shutdown_helper PRIVATE fks_core)
fks_add_test(tst_shutdown LIBS fks_core ENV "QT_QPA_PLATFORM=offscreen")
target_compile_definitions(tst_shutdown PRIVATE
    FKS_SHUTDOWN_HELPER="$<TARGET_FILE:tst_shutdown_helper>")
add_dependencies(tst_shutdown tst_shutdown_helper)
# It resolves an 18,000-song catalogue several times; slow machines need longer.
set_tests_properties(tst_shutdown PROPERTIES TIMEOUT 1500)

# Updates: signatures, the feed's rules, checking and downloading over a
# local test server (test-only keys in data/update).
fks_add_test(tst_updater LIBS fks_core ENV "QT_QPA_PLATFORM=offscreen")
target_compile_definitions(tst_updater PRIVATE FKS_UPDATE_TEST_DATA="${CMAKE_CURRENT_SOURCE_DIR}/data/update")

# Windows CI: the update code end to end against a real installer (never packaged).
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/data/update/test-a.pub.hex" FKS_TEST_PUBLIC_KEY)
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/data/update/test-a.priv.hex" FKS_TEST_PRIVATE_KEY)
string(STRIP "${FKS_TEST_PUBLIC_KEY}" FKS_TEST_PUBLIC_KEY)
string(STRIP "${FKS_TEST_PRIVATE_KEY}" FKS_TEST_PRIVATE_KEY)
add_executable(fks-update-e2e fks-update-e2e.cpp)
target_link_libraries(fks-update-e2e PRIVATE fks_core)
target_compile_definitions(fks-update-e2e PRIVATE
    FKS_TEST_PUBLIC_KEY="${FKS_TEST_PUBLIC_KEY}" FKS_TEST_PRIVATE_KEY="${FKS_TEST_PRIVATE_KEY}")

# Windows clean-machine CI installs this as an older real application and
# lets its normal start-up UI perform the update. It is a test target only;
# package.ps1 always packages the production executable above.
add_executable(FrankiesKaraokeStudio-updatetest WIN32 ../src/main.cpp)
target_link_libraries(FrankiesKaraokeStudio-updatetest PRIVATE fks_core)
target_compile_definitions(FrankiesKaraokeStudio-updatetest PRIVATE
    FKS_VERSION="0.0.1" FKS_UPDATE_TESTING FKS_TEST_PUBLIC_KEY="${FKS_TEST_PUBLIC_KEY}")
if(WIN32)
    target_sources(FrankiesKaraokeStudio-updatetest PRIVATE
        "${CMAKE_SOURCE_DIR}/packaging/icon/FrankiesKaraokeStudio.rc")
endif()
if(MSVC)
    target_compile_options(FrankiesKaraokeStudio-updatetest PRIVATE
        "$<$<COMPILE_LANGUAGE:CXX>:/W4;/utf-8;/permissive->")
    if(FKS_WARNINGS_AS_ERRORS)
        target_compile_options(FrankiesKaraokeStudio-updatetest PRIVATE "$<$<COMPILE_LANGUAGE:CXX>:/WX>")
    endif()
else()
    target_compile_options(FrankiesKaraokeStudio-updatetest PRIVATE -Wall -Wextra -Wpedantic)
    if(FKS_WARNINGS_AS_ERRORS)
        target_compile_options(FrankiesKaraokeStudio-updatetest PRIVATE -Werror)
    endif()
endif()

# The Song Maker engine's word timer (packaging/maker/engine/fks_align.py):
# the pieces that need no model (the path's own tests need numpy, and are
# skipped without it).
find_package(Python3 COMPONENTS Interpreter QUIET)
if(Python3_Interpreter_FOUND)
    add_test(NAME test_fks_align
             COMMAND ${Python3_EXECUTABLE} -I -B ${CMAKE_SOURCE_DIR}/tools/maker-timing/test_fks_align.py)
    add_test(NAME test_fks_roformer
             COMMAND ${Python3_EXECUTABLE} -I -B ${CMAKE_SOURCE_DIR}/tools/maker-timing/test_fks_roformer.py)
    add_test(NAME test_fks_separate
             COMMAND ${Python3_EXECUTABLE} -I -B ${CMAKE_SOURCE_DIR}/tools/maker-timing/test_fks_separate.py)
endif()
