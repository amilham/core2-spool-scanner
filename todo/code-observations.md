# Code observations

Append findings to their section. Columns V and R track verification and resolution (☐ open, ☑ complete). Keep the introducing commit in Hash. Use low, medium, or high severity. Strike through the finding on resolution and retain its row.

## Other

| V | R | Severity | Hash | Location | Finding |
| --- | --- | --- | --- | --- | --- |
| ☑ | ☐ | Low | `e128532` | `src/CatalogManager.cpp:238` | The embedded Bambu fallback looks up only the variant ID. A record carrying a known variant with a conflicting material ID can inherit that embedded color when no exact runtime entry matches. |
