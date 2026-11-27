# Still Design System

Still 0.3 uses reusable Win32, Direct2D, and DirectWrite components for the browser shell. The central implementation lives in `src/design.hpp` and `src/design.cpp`. Native edit fields handle input, selection, and IME composition. Win32 provides the title bar, menus, and dialogs. WebView2 renders and exposes web content through its own accessibility tree.

| Area | Still 0.3 |
| --- | --- |
| Spacing | 4-DIP grid. Core steps are 4, 8, 12, 16, 24, and 32 DIPs. |
| Geometry | 32-DIP controls and tab rows, 48-DIP toolbar, 224-DIP sidebar. Corners use 4, 6, or 8 DIPs. |
| Typography | Segoe UI Variable Small, Text, and Display. DirectWrite falls back to Segoe UI on Windows systems without the variable family. |
| Color | Semantic canvas, chrome, rail, accent, text, divider, and interaction colors. System, light, and dark appearances share component geometry. Windows High Contrast uses system colors and a visible focus outline. |
| Elevation | Dividers distinguish the toolbar, side rail, and content. Win32 owns the menu and window elevation. Optional Mica uses the Windows title bar material on supported systems. |
| Motion | 120 ms eased hover transitions. The timer stops at the end of a transition. Still respects the Windows client-area animation setting. |
| Iconography | Microsoft Fluent System Icons, converted to Direct2D geometry from upstream revision `a3de63245b4fa49c30e20d9838593a105affe774`. The conversion tool and upstream MIT license are included in the source. |

The shared painter provides icon buttons, labeled buttons, fields, list rows, and tabs. Disabled controls use subdued text and icons. Focus uses an inset outline. Active tabs use an accent marker and stronger text. Sleeping tabs get a sleep icon and muted text. Pinned tabs group at the start of the list, and pinning and background resource protection are independent.

## Development gallery

From a configured MSVC environment, enable the opt-in gallery target.

```powershell
cmake -S . -B build -DSTILL_DESIGN_GALLERY=ON
cmake --build build --config Release --target StillGallery
```

Run `StillGallery.exe` from the build output directory. Use the theme and Mica controls to check appearance. The gallery has real hover, press, focus, selection, and disabled states for buttons and rows, along with a native field and selectable sample tabs. Use Tab and Shift+Tab to move through controls and Enter or Space to activate them. The gallery is excluded from the installed browser.

## Layout and keyboard behavior

The vertical sidebar collapses automatically below 800 DIPs. A wide window restores the user's previous sidebar preference. Horizontal tabs reserve space above the toolbar. Both layouts keep the selected tab in view when it changes and expose a complete tab list through All tabs. The sidebar shows up to four website shortcuts, with more available through All tabs and Bookmarks.

Press F6 to move from the address field to the browser controls, then to web content when a page is present. Tab and Shift+Tab move through the painted controls. Enter or Space triggers the focused control. Shift+F10 opens actions for the focused tab or the current tab. Right-click opens the same actions, and middle-click closes a tab. Native Windows and WebView2 accessibility apply to the edit fields, menus, and web content. The painted controls support keyboard focus and activation.

[Fluent 2 typography](https://fluent2.microsoft.design/typography/) · [Fluent 2 layout](https://fluent2.microsoft.design/layout/) · [Fluent System Icons](https://github.com/microsoft/fluentui-system-icons/tree/a3de63245b4fa49c30e20d9838593a105affe774) · [DWM system backdrop](https://learn.microsoft.com/en-us/windows/win32/api/dwmapi/ne-dwmapi-dwm_systembackdrop_type)
