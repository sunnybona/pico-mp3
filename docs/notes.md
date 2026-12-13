# Notes Dec 13th 2026
Finally free from classes! back to making this MP3 player..

Today I'm pulling data from the mp3 file for the first time; learning that the first thing
an mp3 player typically does is pull and decode the 'ID3v2' tag.

This tag placed at the beginning of the mp3 file holds metadata about the audio including the song title, artist title, even an image file for the album cover... A lot can be done with them.

What I care about is reading the ID3v2 header....
## ID3v2 Tag header
The structure of the ID3v2 header:
ID3v2.x Header (10 bytes)
| ID3 tag identifier   | Version | Revision | Flags  | Size |
|:---------------------|:--------|:---------|:-------|:-----|
| 3 bytes String "ID3" | 1 byte  | 1 byte   | 1 byte | 4 bytes (synchronization-safe integer) |

Here's the breakdown:
- ID3 tag identifier : first 3 bytes, literally stores the string "ID3" (to say an ID3 tag follows).
- Version : 4th byte, a version number used to determine how tag frames are decoded.
- Revision : 5th byte, rev number is part of the version number.
- Flags : 6th byte, depends on tag version but contains info about the media.
- Size : last 4 bytes, which stores the length of the tag itself. (used like "media starts here")

### Decoding the size
The MSB (7th bit) in each byte of the size is set to zero, the remaining 28 bits represent the actual
value. To decode it, convert the 4byte value to binary, then rewrite the number, removing the 7th bit from
each byte, acquiring a 28-bit number defining the length of the tag.
Encoding performs these operations in reverse.

This form of integer is known as a *synchronation safe integer*.
