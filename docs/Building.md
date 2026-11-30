# Build Still

Use Visual Studio Build Tools 2022 with Desktop development with C++, a Windows SDK, and CMake 3.25 or newer. CMake fetches pinned versions of the WebView2 SDK, SQLite, miniz, and nlohmann/json.

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release --target Still
```

The MSVC build produces `build/Release/Still.exe` with the WebView2 loader linked in. The browser uses the installed Evergreen WebView2 Runtime. Enable `STILL_DESIGN_GALLERY` to build the separate development gallery.
