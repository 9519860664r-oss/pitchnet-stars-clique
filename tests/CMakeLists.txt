# Unit tests.
#
# Each test is a standalone executable with its own main(), matching the style
# the files were already written in. They link pitchnet_core, which exposes the
# JUCE modules PUBLIC, so a test gets every include path it needs by linking
# that one target.
#
# Built only when PITCHNET_BUILD_TESTS=ON, so a normal build and CI are
# unaffected:
#
#   cmake -B build -DPITCHNET_BUILD_TESTS=ON
#   cmake --build build
#   ctest --test-dir build --output-on-failure

set(PITCHNET_TEST_SOURCES
    ArchiveMemoryTests.cpp
    AraRegionMergeTests.cpp
    AudioChangeBoundsTests.cpp
    PsolaVoicingTests.cpp
    AraRegionSliceTests.cpp
    BackgroundWorkLimiterTests.cpp
    F0RepairTests.cpp
    InstanceRegistryTests.cpp
    FormantShiftTests.cpp
    HostSyncTempoTests.cpp
    NoteClipboardTests.cpp
    NoteDeleteTests.cpp
    NoteMacrosTests.cpp
    DoubleTimingTests.cpp
    NoteNameParseTests.cpp
    NoteGainCurveTests.cpp
    NonAraLifecycleTests.cpp
    OriginalWaveformRestoreTests.cpp
    PitchDrawingTests.cpp
    PitchDriftTests.cpp
    PluginStateArchiveTests.cpp
    ProjectModificationRangeTests.cpp
    ProjectTimelineOffsetTests.cpp
    RenderDeterminismTests.cpp
    RenderRetryTests.cpp
    RenderTransactionTests.cpp
    ReplaceRangesTests.cpp
    SynthesisTimingTests.cpp
    TimelineCoordinateTests.cpp
    TuningTests.cpp
    VisualWaveformEnvelopeTests.cpp)

foreach(test_source IN LISTS PITCHNET_TEST_SOURCES)
    get_filename_component(test_name ${test_source} NAME_WE)

    add_executable(${test_name} ${test_source})
    target_link_libraries(${test_name} PRIVATE pitchnet_core)
    target_compile_features(${test_name} PRIVATE cxx_std_17)

    # The tests assert on results rather than returning a failure code, so a
    # failed assertion aborts the process and CTest sees a non-zero exit.
    add_test(NAME ${test_name} COMMAND ${test_name})

    # NOTE: assert() compiles to nothing under NDEBUG, which release
    # configurations set - so a test written with bare assert() passes
    # vacuously there. Undefining NDEBUG for the target is not the fix: it
    # changes the compile flags for every JUCE source the target pulls in,
    # forcing a full rebuild of JUCE per test. Tests should use a check macro
    # that does not depend on NDEBUG instead; see TestAssert.h.
endforeach()

if(WIN32)
    add_custom_command(TARGET RenderRetryTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${ONNXRUNTIME_DLL_DIR}/onnxruntime.dll"
            "$<TARGET_FILE_DIR:RenderRetryTests>/onnxruntime.dll"
        VERBATIM)
    add_custom_command(TARGET RenderDeterminismTests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${ONNXRUNTIME_DLL_DIR}/onnxruntime.dll"
            "$<TARGET_FILE_DIR:RenderDeterminismTests>/onnxruntime.dll"
        VERBATIM)
endif()

# The real linked-track coordinator lives in the plug-in shared code.
if(TARGET PitchNetPlugin)
    target_link_libraries(DoubleTimingTests PRIVATE PitchNetPlugin)
    target_compile_definitions(DoubleTimingTests PRIVATE PITCHNET_TEST_PLUGIN_UNISON=1)
    if(WIN32)
        add_executable(ProcessorMemoryTests ProcessorMemoryTests.cpp)
        target_link_libraries(ProcessorMemoryTests PRIVATE pitchnet_core PitchNetPlugin psapi)
        target_compile_features(ProcessorMemoryTests PRIVATE cxx_std_17)
        add_custom_command(TARGET ProcessorMemoryTests POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${ONNXRUNTIME_DLL_DIR}/onnxruntime.dll"
                "$<TARGET_FILE_DIR:ProcessorMemoryTests>/onnxruntime.dll"
            VERBATIM)
        add_test(NAME ProcessorMemoryTests COMMAND ProcessorMemoryTests)
    endif()
    if(ARA_AVAILABLE)
        # The plug-in wrapper normally supplies the ARA implementation. The
        # test executable owns main(), so include only the JUCE ARA client.
        set(ara_client "${CMAKE_CURRENT_SOURCE_DIR}/../third_party/JUCE/modules/juce_audio_plugin_client/juce_audio_plugin_client_ARA.cpp")
        target_sources(DoubleTimingTests PRIVATE "${ara_client}")
        if(TARGET ProcessorMemoryTests)
            target_sources(ProcessorMemoryTests PRIVATE "${ara_client}")
        endif()
        set_source_files_properties("${ara_client}" PROPERTIES
            COMPILE_DEFINITIONS JucePlugin_Build_Standalone=1)
    endif()
endif()

# Exercise the piano roll's pitch controls without opening an editor.
target_link_libraries(PitchDriftTests PRIVATE pitchnet_ui)

# The capture state machine belongs to the plug-in rather than pitchnet_core.
target_sources(NonAraLifecycleTests PRIVATE
    ../Source/Plugin/NonAraCaptureController.cpp)

add_executable(PitchMacroScopeTests PitchMacroScopeTests.cpp)
target_link_libraries(PitchMacroScopeTests PRIVATE pitchnet_core)
target_compile_features(PitchMacroScopeTests PRIVATE cxx_std_17)
add_test(NAME PitchMacroScopeTests COMMAND PitchMacroScopeTests)

if(ONNXRUNTIME_FOUND)
    add_executable(GameFallbackTests GameFallbackTests.cpp)
    target_link_libraries(GameFallbackTests PRIVATE pitchnet_core)
    target_compile_features(GameFallbackTests PRIVATE cxx_std_17)
    add_test(NAME GameFallbackTests COMMAND GameFallbackTests)
    set_tests_properties(GameFallbackTests PROPERTIES
        WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}")
    if(WIN32)
        add_custom_command(TARGET GameFallbackTests POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${ONNXRUNTIME_DLL_DIR}/onnxruntime.dll"
                "$<TARGET_FILE_DIR:GameFallbackTests>/onnxruntime.dll"
            VERBATIM)
    endif()
endif()

# Offline analysis -> resynthesis probe for timing checks; not a CTest test,
# it needs the models and an input WAV. See tools/ResynthProbe.cpp.
add_executable(ResynthProbe ../tools/ResynthProbe.cpp)
target_link_libraries(ResynthProbe PRIVATE pitchnet_core)
target_compile_features(ResynthProbe PRIVATE cxx_std_17)

add_executable(TrackUndoTests TrackUndoTests.cpp)
target_link_libraries(TrackUndoTests PRIVATE pitchnet_core)
target_compile_features(TrackUndoTests PRIVATE cxx_std_17)
add_test(NAME TrackUndoTests COMMAND TrackUndoTests)

add_executable(TrackGestureTests TrackGestureTests.cpp)
target_link_libraries(TrackGestureTests PRIVATE pitchnet_ui)
target_compile_features(TrackGestureTests PRIVATE cxx_std_17)
add_test(NAME TrackGestureTests COMMAND TrackGestureTests)

add_executable(CreditsLinkTests CreditsLinkTests.cpp)
target_link_libraries(CreditsLinkTests PRIVATE pitchnet_ui)
target_compile_features(CreditsLinkTests PRIVATE cxx_std_17)
add_test(NAME CreditsLinkTests COMMAND CreditsLinkTests)

add_executable(PitchMacroRenderTests PitchMacroRenderTests.cpp)
target_link_libraries(PitchMacroRenderTests PRIVATE pitchnet_ui)
target_compile_features(PitchMacroRenderTests PRIVATE cxx_std_17)
add_test(NAME PitchMacroRenderTests COMMAND PitchMacroRenderTests)

# Loads a built VST3 like a host without ARA and screenshots its editor.
# Not a CTest test: it needs a display and an installed plug-in.
add_executable(PluginHostProbe ../tools/PluginHostProbe.cpp)
target_link_libraries(PluginHostProbe PRIVATE
    juce::juce_audio_processors
    juce::juce_audio_formats
    juce::juce_gui_extra
    juce::juce_recommended_config_flags)
target_compile_definitions(PluginHostProbe PRIVATE
    JUCE_PLUGINHOST_VST3=1
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0
    JUCE_STANDALONE_APPLICATION=1
    JUCE_MODAL_LOOPS_PERMITTED=1)
target_compile_features(PluginHostProbe PRIVATE cxx_std_17)

if(WIN32)
    add_executable(WindowsReleaseTests WindowsReleaseTests.cpp)
    target_link_libraries(WindowsReleaseTests PRIVATE juce::juce_core)
    target_compile_features(WindowsReleaseTests PRIVATE cxx_std_17)
    add_test(NAME WindowsReleaseTests COMMAND WindowsReleaseTests)

    add_test(NAME WindowsVst3ModelBundle
        COMMAND "${CMAKE_COMMAND}"
            "-DMODEL_BUNDLE_DIR=${PITCHNET_VST3_MODELS}"
            "-DMODEL_SOURCE_DIR=${MODELS_DIR}"
            "-DROOT_MODELS=${VST3_MODEL_FILES}"
            "-DGAME_MODELS=${REQUIRED_GAME_MODELS}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/WindowsVst3ModelBundle.cmake")
endif()

# Offline comparison with local recordings and the production vocoder.
add_executable(PitchTransparencyProbe EXCLUDE_FROM_ALL ../tools/PitchTransparencyProbe.cpp)
target_link_libraries(PitchTransparencyProbe PRIVATE pitchnet_core)
target_compile_features(PitchTransparencyProbe PRIVATE cxx_std_17)
if(WIN32)
    add_custom_command(TARGET PitchTransparencyProbe POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${ONNXRUNTIME_DLL_DIR}/onnxruntime.dll"
            "$<TARGET_FILE_DIR:PitchTransparencyProbe>/onnxruntime.dll"
        VERBATIM)
endif()

# PitchNet Key's detector over local files, without a host.
add_executable(KeyProbe EXCLUDE_FROM_ALL ../tools/KeyProbe.cpp ../Source/KeyPlugin/KeyDetector.cpp
    ../Source/KeyPlugin/KeyNet.cpp ../Source/KeyPlugin/KeyNetWeights.cpp)
target_link_libraries(KeyProbe PRIVATE
    juce::juce_audio_formats
    juce::juce_dsp
    juce::juce_recommended_config_flags)
target_compile_definitions(KeyProbe PRIVATE JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_USE_MP3AUDIOFORMAT=1)
target_compile_features(KeyProbe PRIVATE cxx_std_17)

# The line between PitchNet Key and PitchNet, and the key detector.
add_executable(KeyLinkTests KeyLinkTests.cpp
    ../Source/KeyLink/KeyLink.cpp
    ../Source/KeyPlugin/KeyDetector.cpp
    ../Source/KeyPlugin/KeyNet.cpp
    ../Source/KeyPlugin/KeyNetWeights.cpp)
target_link_libraries(KeyLinkTests PRIVATE pitchnet_core)
target_compile_features(KeyLinkTests PRIVATE cxx_std_17)
add_test(NAME KeyLinkTests COMMAND KeyLinkTests)

# PitchNet Key as a host sees it, without its window.
if(TARGET PitchNetKey)
    add_executable(KeyPluginTests KeyPluginTests.cpp)
    target_link_libraries(KeyPluginTests PRIVATE PitchNetKey
        juce::juce_audio_processors juce::juce_audio_formats juce::juce_dsp juce::juce_gui_extra)
    target_compile_features(KeyPluginTests PRIVATE cxx_std_17)
    add_test(NAME KeyPluginTests COMMAND KeyPluginTests)
endif()

# These share one named memory with every PitchNet that is running.
foreach(test_name IN ITEMS KeyLinkTests KeyPluginTests ProcessorMemoryTests)
    if(TEST ${test_name})
        set_tests_properties(${test_name} PROPERTIES RESOURCE_LOCK PitchNetKeyMemory)
    endif()
endforeach()
