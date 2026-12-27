# miniaudio 0.11.26

Upstream [tag 0.11.26](https://github.com/mackron/miniaudio/tree/0.11.26).
The unmodified single header has SHA-256 `6b376c7fbb1352ba1e0e432ab66069b335ea9405e45cb6c30b97ef0f3c9c3e0e`.
Use under the MIT No Attribution option in [LICENSE](LICENSE).

The Windows build enables WASAPI playback and WAV, FLAC and MP3 decoding.
Only Audio/AudioBackend.cpp includes the implementation.
The engine owns the transport, mixer, streaming windows and procedural synthesis.
