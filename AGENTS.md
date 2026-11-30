# Project directives
- This is a web radio and a SD card Media player: once a track is playing it should never be interrupted because of insufficiewnt resources. this rule is critical and should never be overriden by any request unless user has requested the track to pause or stop.
- all actions made directly on device should always be reflected as soon as possible on web interface and vice versa.
- web radio and sd card have different latencies and volume of data processed, code should always take this onto consideration