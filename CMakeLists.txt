cmake_minimum_required(VERSION 3.22)
project(MIDIVideoPlayer VERSION 3.5.0 LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
include(FetchContent)
FetchContent_Declare(JUCE
  GIT_REPOSITORY https://github.com/juce-framework/JUCE.git
  GIT_TAG 8.0.6
  GIT_SHALLOW TRUE)
FetchContent_MakeAvailable(JUCE)
juce_add_gui_app(MIDIVideoPlayer PRODUCT_NAME "MIDI Player 3.5" COMPANY_NAME "Nicolas" BUNDLE_ID "fr.nicolas.midivideoplayer")
juce_generate_juce_header(MIDIVideoPlayer)
target_sources(MIDIVideoPlayer PRIVATE Source/Main.cpp)
target_compile_definitions(MIDIVideoPlayer PRIVATE JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_PLUGINHOST_VST3=1)
if(MSVC)
  # Keep accented French UI strings consistently UTF-8 on Windows.
  target_compile_options(MIDIVideoPlayer PRIVATE /utf-8)
endif()
target_link_libraries(MIDIVideoPlayer PRIVATE juce::juce_audio_utils juce::juce_audio_processors juce::juce_gui_extra juce::juce_recommended_config_flags juce::juce_recommended_warning_flags)

# Companion standalone audio router. It receives the private named-pipe stream
# emitted by MIDI Video Player and outputs it through a selectable audio device.
juce_add_gui_app(MIDIAudioRouter PRODUCT_NAME "MIDI Audio Router" COMPANY_NAME "Nicolas" BUNDLE_ID "fr.nicolas.midiaudiorouter")
juce_generate_juce_header(MIDIAudioRouter)
target_sources(MIDIAudioRouter PRIVATE Source/AudioRouterMain.cpp)
target_compile_definitions(MIDIAudioRouter PRIVATE JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0)
if(MSVC)
  target_compile_options(MIDIAudioRouter PRIVATE /utf-8)
endif()
target_link_libraries(MIDIAudioRouter PRIVATE juce::juce_audio_utils juce::juce_gui_extra juce::juce_recommended_config_flags juce::juce_recommended_warning_flags)
