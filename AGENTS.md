# Project directives
- This is a web radio and a SD card Media player: once a track is playing it should never be interrupted because of insufficiewnt resources. this rule is critical and should never be overriden by any request unless user has requested the track to pause or stop.
- all actions made directly on device should always be reflected as soon as possible on web interface and vice versa.
- web radio and sd card have different latencies and volume of data processed, code should always take this onto consideration

## Development efficiency

- Keep responses concise and technical.
- Inspect only files relevant to the requested task.
- Search for relevant symbols before reading entire files.
- Prefer targeted changes.
- Avoid unrelated refactoring.
- Review the Git diff before expanding the investigation.
- Do not repeat completed investigations without new evidence.
- Run targeted tests first.
- Avoid repeated full builds unless necessary.
- Summarise build output and report relevant errors.
- Do not spawn additional agents unless explicitly requested.
- Avoid generating documentation unless requested.
- For complex debugging, establish a hypothesis and
  validate it before making changes.
- Preserve existing functionality and project conventions.
