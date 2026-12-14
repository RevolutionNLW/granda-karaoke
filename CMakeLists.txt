cmake_minimum_required(VERSION 3.22)

project(FrankiesKaraokeStudio VERSION 0.2.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_AUTOMOC ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Debug CACHE STRING "Build type" FORCE)
endif()

find_package(Qt6 6.5 REQUIRED COMPONENTS Core Gui Widgets Sql Network)
include(cmake/GStreamer.cmake)

# Development runs link against the SDK in place. Packaging/deployment of the
# GStreamer runtime is a later milestone.
if(GSTREAMER_LIBRARY_DIR)
    set(CMAKE_BUILD_RPATH "${GSTREAMER_LIBRARY_DIR}")
endif()

# CDG decoding: plain C++ with no Qt or GStreamer dependency, so it can be
# tested in isolation.
add_library(fks_cdg STATIC
    src/cdg/CdgDecoder.cpp
    src/cdg/CdgDecoder.h
    src/cdg/CdgEncoder.cpp
    src/cdg/CdgEncoder.h
    src/cdg/CdgTitleFrames.cpp
    src/cdg/CdgTitleFrames.h
)
target_include_directories(fks_cdg PUBLIC src)

# Modern timed lyrics (.fkslyrics) and their painting: used by the player
# everywhere and by the Song Maker.
add_library(fks_lyrics STATIC
    src/lyrics/FksIntro.cpp
    src/lyrics/FksIntro.h
    src/lyrics/LyricsPainter.cpp
    src/lyrics/LyricsPainter.h
    src/lyrics/ModernLyrics.cpp
    src/lyrics/ModernLyrics.h
)
target_include_directories(fks_lyrics PUBLIC src)
target_link_libraries(fks_lyrics PUBLIC fks_music Qt6::Core Qt6::Gui)
# The approved logo for the FKS opening (made from packaging/icon/app-icon-master.png).
qt_add_resources(fks_lyrics fks_branding PREFIX "/branding" BASE resources/branding
    FILES resources/branding/fks-logo-512.png)

# Karaoke Song Maker: timed lyrics and their CD+G (Qt Gui for text).
# GstMp3Startup is not Song Maker code: it sits here because fks_maker is the
# lowest library that uses GStreamer, linked by fks_core and fks-make-song.
add_library(fks_maker STATIC
    src/GstMp3Startup.cpp
    src/GstMp3Startup.h
    src/maker/AudioConvert.cpp
    src/maker/AudioConvert.h
    src/maker/BeatTracker.cpp
    src/maker/BeatTracker.h
    src/maker/CdgIntro.cpp
    src/maker/CdgIntro.h
    src/maker/CdgLyricsWriter.cpp
    src/maker/CdgLyricsWriter.h
    src/maker/IntroAudio.cpp
    src/maker/IntroAudio.h
    src/maker/KaraokeExport.cpp
    src/maker/KaraokeExport.h
    src/maker/KaraokeProject.cpp
    src/maker/KaraokeProject.h
    src/maker/KeptMusic.cpp
    src/maker/KeptMusic.h
    src/maker/LyricsAlignment.cpp
    src/maker/LyricsAlignment.h
    src/maker/LyricsEditing.cpp
    src/maker/LyricsEditing.h
    src/maker/MusicMethods.cpp
    src/maker/MusicMethods.h
    src/maker/ReviewFlags.cpp
    src/maker/ReviewFlags.h
    src/maker/SoundLevel.cpp
    src/maker/SoundLevel.h
    src/maker/MakerEngine.cpp
    src/maker/MakerEngine.h
    src/maker/PartListener.cpp
    src/maker/PartListener.h
    src/maker/VoiceTimer.cpp
    src/maker/VoiceTimer.h
    src/maker/VoiceTiming.cpp
    src/maker/VoiceTiming.h
    src/maker/MusicalTiming.cpp
    src/maker/MusicalTiming.h
    src/maker/PlaybackLyrics.cpp
    src/maker/PlaybackLyrics.h
    src/maker/PreviewAudio.cpp
    src/maker/PreviewAudio.h
    src/maker/SongSaver.cpp
    src/maker/SongSaver.h
    src/maker/SongLyrics.cpp
    src/maker/SongLyrics.h
    src/maker/Waveform.cpp
    src/maker/Waveform.h
)
target_include_directories(fks_maker PUBLIC src)
target_link_libraries(fks_maker PUBLIC fks_cdg fks_lyrics fks_library Qt6::Core Qt6::Gui GStreamer::GStreamer)

add_executable(fks-make-song tools/fks-make-song.cpp)
target_link_libraries(fks-make-song PRIVATE fks_maker)

# Musical keys and key detection from decoded audio: plain C++ with no Qt or
# GStreamer dependency, so it can be tested in isolation.
add_library(fks_music STATIC
    src/music/AudibleEnd.cpp
    src/music/AudibleEnd.h
    src/music/KeyDetector.cpp
    src/music/KeyDetector.h
    src/music/MusicalKey.cpp
    src/music/MusicalKey.h
)
target_include_directories(fks_music PUBLIC src)

# Read-only song-library parsing primitives.  This target deliberately has no
# UI or media-playback dependency so the parsers remain independently testable.
add_library(fks_library STATIC
    src/AppStorage.cpp
    src/AppStorage.h
    src/library/Catalogue.cpp
    src/library/Catalogue.h
    src/library/CatalogueTools.cpp
    src/library/CatalogueTools.h
    src/library/ContentIdentity.cpp
    src/library/ContentIdentity.h
    src/library/KaraokeLabels.cpp
    src/library/KnownLibraryRoots.cpp
    src/library/UserStateStore.cpp
    src/library/KaraokeLabels.h
    src/library/FilenameParser.cpp
    src/library/FilenameParser.h
    src/library/Id3Reader.cpp
    src/library/Id3Reader.h
    src/library/LibraryScanner.cpp
    src/library/LibraryScanner.h
    src/library/MetadataResolver.cpp
    src/library/MetadataResolver.h
    src/library/MetadataOverrideStore.cpp
    src/library/MetadataOverrideStore.h
    src/library/SidecarParser.cpp
    src/library/SidecarParser.h
    src/library/SongKeys.cpp
    src/library/SongKeys.h
    src/library/TitleScreenText.cpp
    src/library/TitleScreenText.h
    src/library/WritePriority.cpp
    src/library/WritePriority.h
    src/library/ZipDirectory.cpp
    src/library/ZipDirectory.h
)
target_include_directories(fks_library PUBLIC src)
target_link_libraries(fks_library PUBLIC fks_cdg fks_music Qt6::Core Qt6::Sql)

# Local title-screen OCR (Apple Vision on macOS). Platform code is isolated
# here; other platforms build a stub that reports no engine.
if(APPLE)
    enable_language(OBJCXX)
    add_library(fks_ocr STATIC src/ocr/PlatformTitleScreenOcr.h src/ocr/PlatformTitleScreenOcr_mac.mm)
    set_source_files_properties(src/ocr/PlatformTitleScreenOcr_mac.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
    target_link_libraries(fks_ocr PUBLIC fks_library PRIVATE "-framework Vision" "-framework CoreGraphics" "-framework Foundation")
else()
    add_library(fks_ocr STATIC src/ocr/PlatformTitleScreenOcr.h src/ocr/PlatformTitleScreenOcr_none.cpp)
    target_link_libraries(fks_ocr PUBLIC fks_library)
endif()

target_include_directories(fks_ocr PUBLIC src)

# User-owned playlists live separately from the rebuildable song catalogue.
# This target has no widgets or media-playback dependency.
add_library(fks_playlist STATIC
    src/playlist/PlaylistStore.cpp
    src/playlist/PlaylistStore.h
    src/playlist/PlaylistTypes.h
)
target_include_directories(fks_playlist PUBLIC src)
target_link_libraries(fks_playlist PUBLIC Qt6::Core Qt6::Sql PRIVATE fks_library)

add_executable(fks-catalogue tools/fks-catalogue.cpp)
# fks_ocr brings fks_library (and fks_cdg) with it.
target_link_libraries(fks-catalogue PRIVATE fks_ocr)

# Application core shared by the executable and the tests.
add_library(fks_core STATIC
    src/AppPreferences.cpp
    src/AppPreferences.h
    src/AudibleEnds.cpp
    src/AudibleEnds.h
    src/AudioOutputs.cpp
    src/BackgroundWork.cpp
    src/BackgroundWork.h
    src/AudioOutputs.h
    src/LibraryController.cpp
    src/LibraryController.h
    src/LibraryResultsModel.cpp
    src/LibraryResultsModel.h
    src/LibraryView.cpp
    src/LibraryView.h
    src/MetadataReviewDialog.cpp
    src/MetadataReviewDialog.h
    src/PlaylistView.cpp
    src/PlaylistView.h
    src/RememberedSettings.cpp
    src/RememberedSettings.h
    src/Logging.cpp
    src/Logging.h
    src/SongPair.cpp
    src/SongPair.h
    src/SongKeyAnalyser.cpp
    src/SongKeyAnalyser.h
    src/SongKeyPicker.cpp
    src/SongKeyPicker.h
    src/SongSettings.cpp
    src/SongSettings.h
    src/KaraokePlayer.cpp
    src/KaraokePlayer.h
    src/LyricsView.cpp
    src/LyricsView.h
    src/playlist/PlaylistPlayback.cpp
    src/playlist/PlaylistPlayback.h
    src/platform/DisplaySleepBlocker.cpp
    src/platform/DisplaySleepBlocker.h
    src/platform/EcdsaSignature.cpp
    src/platform/EcdsaSignature.h
    src/platform/UpdateInstall.cpp
    src/platform/UpdateInstall.h
    src/platform/SingleInstance.cpp
    src/platform/SingleInstance.h
    src/MainWindow.cpp
    src/MainWindow.h
    src/SettingsDialog.cpp
    src/SongMakerCheck.cpp
    src/SongMakerCheck.h
    src/SongMakerDialog.cpp
    src/SongMakerDialog.h
    src/RefineTimingDialog.cpp
    src/RefineTimingDialog.h
    src/SongEditor.cpp
    src/SongEditor.h
    src/SongPreview.cpp
    src/SongPreview.h
    src/SongSharing.cpp
    src/SongSharing.h
    src/ReceiveSongsDialog.cpp
    src/ReceiveSongsDialog.h
    # Song sharing (private song delivery): separate from program updates.
    src/platform/SongsSecretStore.cpp
    src/platform/SongsSecretStore.h
    src/songs/Connection.cpp
    src/songs/Connection.h
    src/songs/S3Client.cpp
    src/songs/S3Client.h
    src/songs/SigV4.cpp
    src/songs/SigV4.h
    src/songs/SongDelivery.cpp
    src/songs/SongDelivery.h
    src/songs/SongManifest.cpp
    src/songs/SongManifest.h
    src/SongTimeline.cpp
    src/SongTimeline.h
    src/SettingsDialog.h
    src/update/UpdateKeys.h
    src/update/UpdateManifest.cpp
    src/update/UpdateManifest.h
    src/update/Updater.cpp
    src/update/Updater.h
    src/SmartAutoplayEnd.cpp
    src/SmartAutoplayEnd.h
    src/SelfCheck.cpp
    src/SelfCheck.h
    src/Shutdown.cpp
    src/Shutdown.h
    src/ui/Controls.cpp
    src/ui/Controls.h
    src/ui/ElidedLabel.cpp
    src/ui/ElidedLabel.h
    src/ui/NowPlayingLine.cpp
    src/ui/NowPlayingLine.h
    src/ui/Shortcuts.cpp
    src/ui/Shortcuts.h
    src/ui/Splash.cpp
    src/ui/Splash.h
    src/ui/Theme.cpp
    src/ui/Theme.h
)
target_include_directories(fks_core PUBLIC src)
target_link_libraries(fks_core PUBLIC fks_ocr fks_playlist fks_maker Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Network GStreamer::GStreamer)

if(APPLE)
    target_link_libraries(fks_core PRIVATE "-framework IOKit" "-framework CoreFoundation" "-framework Security")
elseif(WIN32)
    target_link_libraries(fks_core PRIVATE bcrypt crypt32)
endif()

add_executable(fks-songs tools/fks-songs.cpp)
target_link_libraries(fks-songs PRIVATE fks_core)

# Checks the key detector on real songs, read in place (see README).
add_executable(fks-song-keys tools/fks-song-keys.cpp)
target_link_libraries(fks-song-keys PRIVATE fks_core)

add_executable(FrankiesKaraokeStudio MACOSX_BUNDLE WIN32 src/main.cpp)
target_link_libraries(FrankiesKaraokeStudio PRIVATE fks_core)
target_compile_definitions(FrankiesKaraokeStudio PRIVATE FKS_VERSION="${PROJECT_VERSION}")
set_target_properties(FrankiesKaraokeStudio PROPERTIES
    MACOSX_BUNDLE_BUNDLE_NAME "Frankie's Karaoke Studio"
    MACOSX_BUNDLE_GUI_IDENTIFIER "com.granda.FrankiesKaraokeStudio"
    MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION}"
)

# The application icon, made from the approved artwork by
# packaging/icon/make_icons.py (Finder, the Dock; Explorer, the taskbar).
if(APPLE)
    set(FKS_APP_ICON "${CMAKE_CURRENT_SOURCE_DIR}/packaging/icon/FrankiesKaraokeStudio.icns")
    target_sources(FrankiesKaraokeStudio PRIVATE "${FKS_APP_ICON}")
    set_source_files_properties("${FKS_APP_ICON}" PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
    set_target_properties(FrankiesKaraokeStudio PROPERTIES MACOSX_BUNDLE_ICON_FILE FrankiesKaraokeStudio.icns)
elseif(WIN32)
    enable_language(RC)
    target_sources(FrankiesKaraokeStudio PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/packaging/icon/FrankiesKaraokeStudio.rc")
endif()

# CI turns warnings into errors: the build must stay free of warnings.
option(FKS_WARNINGS_AS_ERRORS "Treat compiler warnings in the program's own code as errors" OFF)
foreach(_target fks_cdg fks_lyrics fks_music fks_library fks_ocr fks_playlist fks_maker fks-catalogue fks-make-song fks_core fks-songs fks-song-keys FrankiesKaraokeStudio)
    if(MSVC)
        # C++ only: the icon's resource script is compiled by rc.exe.
        target_compile_options(${_target} PRIVATE "$<$<COMPILE_LANGUAGE:CXX>:/W4;/utf-8;/permissive->")
        if(FKS_WARNINGS_AS_ERRORS)
            target_compile_options(${_target} PRIVATE "$<$<COMPILE_LANGUAGE:CXX>:/WX>")
        endif()
    else()
        target_compile_options(${_target} PRIVATE -Wall -Wextra -Wpedantic)
        if(FKS_WARNINGS_AS_ERRORS)
            target_compile_options(${_target} PRIVATE -Werror)
        endif()
    endif()
endforeach()

option(FKS_BUILD_TESTS "Build automated tests" ON)
if(FKS_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()
