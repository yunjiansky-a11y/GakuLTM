# v0.9.41 UI Hotfix Report

## Confirmed root cause
Both `SOURCE/ui/app.js` and `SOURCE/GakuLTM.UI/app.js` in the delivered v0.9.41 archive were 0 bytes. The HTML loads `app.js` at the end of the page, so no JavaScript initialization ran. Button handlers, preset loading, scan requests, and WebView bridge requests therefore never started.

## Fix
- Restored the intact v0.9.40 `app.js` (53192 bytes) into both UI source locations.
- Kept v0.9.41 `GakuLTM.cpp`, `index.html`, and `style.css` unchanged.
- Added fail-fast checks in `build.ps1` and `install.ps1` to reject missing or abnormally small `app.js`.

## Compatibility check
The frontend issues 24 distinct `lighting.*` request method names. All 24 names are present in the v0.9.41 native C++ source. This is a static name-presence check, not a runtime integration test.

## Validation
- Restored app.js size: 53192 bytes.
- JavaScript syntax validation (`node --check`): passed.
- Windows PowerShell build/install and in-game GakuMotion connection: not executed here.
- Source-only package; no newly compiled DLL is included.
