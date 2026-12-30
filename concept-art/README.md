# MAPP desktop concepts

These macOS design studies show the intended native workbench using fictional traffic. They illustrate planned interfaces. Implementation and platform evidence are tracked separately in the [coverage register](../docs/coverage.md).

## 1. Welcome

The eclipse introduces the full workbench. Create or open a project, compare saved files, or try the built-in example.

![MAPP welcome screen with Proxy, Replay, Intruder and Compare entry points](welcome-v2.png)

## 2. History

Inspect a captured exchange beside its response. The navigation includes Intruder, and Send to opens a selected request in another tool. Pin A and B select observations for comparison.

![MAPP History with Intruder in the navigation and a selected delivery exchange](history-v2.png)

## 3. Proxy

The Intercept view shows a queue of requests and responses. Edit the selected request, inspect its changes, forward or drop it, or open a copy in Replay or Intruder. The listener address and interception state remain visible.

![MAPP Proxy showing three paused messages and an editable checkout request](proxy.png)

The displayed Content-Length belongs to the original request. The proposed editor recalculates it when forwarding the edited body.

## Earlier studies

The [original welcome](welcome.png), [original history](history.png) and [comparison study](compare.png) remain available for reference. Their navigation predates the Intruder addition.

All screens were generated with the built-in imagegen tool. The [original prompts](prompts.md) and [revision prompts](prompts-v2.md) record the inputs and edits. The eclipse artwork comes from the repository. See the [project artwork and licensing information](../README.md).
