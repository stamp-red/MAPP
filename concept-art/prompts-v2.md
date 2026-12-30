# Revised desktop concept prompts

Generated with the built-in imagegen tool. Welcome and History use their original mockups as edit targets. Proxy uses the revised History as its reference, followed by a single header correction.

## Welcome

```text
Use case: ui-mockup. Edit target is attached MAPP welcome screenshot. Preserve exactly its monochrome eclipse artwork with moths, circular black disc, serif MAPP lettering, restrained macOS titlebar, dimensions, pure black background, spacing, sharp typography and bottom status bar. Only change the onboarding content below the artwork to represent a complete HTTP testing workbench.
Replace the large question with 'Inspect, test and compare your web traffic.' in the same clear white sans-serif typography. Beneath the headline put a single compact quiet silver line 'Proxy · Replay · Intruder · Compare'. Replace first primary white button text with 'New project', icon a simple file with plus. Second outlined button remains 'Open project'. Below the buttons place two quiet text links on one line 'Compare files' and 'Try the example →', separated with generous spacing. All controls fit without shrinking or overlapping the art. Preserve the bottom bar 'Proxy stopped' and 'Local only'. No extra header tabs on this welcome screen. Elegant, calm, high fidelity native desktop design.
```

## History

```text
Use case: ui-mockup. Edit target is the attached MAPP History mockup. Preserve its exact visual style, layout, titlebar, readable typography, table density, neutral charcoal palette and lower request/response pane, 16:10 straight-on native desktop screenshot. Update the navigation to include a new tool. Exact tab order is 'Proxy', 'History', 'Replay', 'Intruder', 'Compare', 'Reports', 'Notebook', with the Review export button at far right. Give Intruder a small restrained crosshair outline icon. Keep History selected with white underline. Compact the nav spacing slightly to fit all seven without crowding, matching original typography.
At the right end of the existing filter toolbar, keep Pin A and Pin B but replace the existing Compare button with an outlined 'Send to' dropdown. All original table rows and inspector data remain as-is. Fine native UI, no clouds, no AI assistant, no web page, no large decorative additions. MAPP is a practical HTTP testing workbench.
```

## Proxy

```text
Use case: ui-mockup. Reference image is the approved MAPP native desktop workbench. Create the same app with its Proxy tab open. Preserve exact titlebar, upper navigation and overall 16:10 composition, native macOS window controls, crisp SF Pro UI and monospace source text. Flat near-black and graphite surfaces, thin separators, restrained 5px radii, white main text. Match reference closely. No browser chrome, hardware or perspective.
Keep top tabs exactly 'Proxy', 'History', 'Replay', 'Intruder', 'Compare', 'Reports', 'Notebook', plus Review export at far right. Proxy is selected with a white underline. Under main nav a fine secondary nav 'Intercept', 'HTTP history', 'WebSocket history', 'Settings', with Intercept selected.
Below this, a slim toolbar. Left a small amber pause symbol and explicit label 'Intercept on' with a toggle, beside it '3 queued'. On right a small mint running dot '127.0.0.1:8080', an 'Open browser' outlined button and a small stop square icon.
Main work area is split. Left sidebar 25% width is an interception queue with header 'Pending messages', three compact entries. The first is selected with bright white left border, label 'POST /checkout' and second line 'shop.test · Request'. Second 'GET /cart' with 'shop.test · Request'. Third '200 /delivery-07' with 'shop.test · Response'. Below sidebar ample empty charcoal space.
Remaining 75% right is a practical request editor. Top strip small amber badge 'Request paused', main destination 'https://shop.test/checkout' with a lock icon. Right end 'Send to Replay' and 'Send to Intruder' subtle buttons. Next row editor tabs 'Raw', 'Fields', 'Hex', 'Changes  1', with Raw selected. Far right 'Revert'.
Editor shows these EXACT lines of syntax-colored monospaced text with line numbers, ample line height:
POST /checkout HTTP/1.1
Host: shop.test
Content-Type: application/json
Accept: application/json
Content-Length: 42

{"delivery":"express","coupon":"DEMO"}
Highlight ONLY the word express in the final line with a pale amber subtle outline. Do not have a second response editor. Below code a small muted inline notice with information icon 'Content-Length recalculated on forward'. The displayed 42 is original pre-edit length, recalculation is clear.
At bottom of this editor a narrow change summary strip, '1 edit' then 'delivery' and a subtle 'standard → express'. Under it a real action toolbar with white primary 'Forward' with right arrow, charcoal outlined 'Drop' with x icon, and dropdown 'Forward all'. Right end a short text 'Waiting for your action'. Bottom app status bar, 'Proxy running' left, '3 messages paused' in middle and 'Local project' right.
Show this as an excellent engineering tool that makes the paused request editable and the send destination clear. Text and controls legible, utilitarian and compact. No warnings, illustration, watermarks or placeholder gibberish.
```

## Proxy header correction

```text
Use case: ui-mockup. Make one precise correction to the provided MAPP Proxy screenshot. Change the raw HTTP header 'Content-Length: 42' to 'Content-Length: 39'. This is the original pre-edit length for {"delivery":"standard","coupon":"DEMO"}. The current body shows express and will become 38 bytes when forwarded. Preserve the existing 'Content-Length recalculated on forward' note. Keep every other element, all text, all buttons, all geometry, code, icons, color and dimensions unchanged.
```
