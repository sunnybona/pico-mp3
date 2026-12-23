# Notes Dec 14th 2026
Yesterday I wrote enough of `mp3_info.c` to be able to read all of the components of the ID3 tag.
The next goal for that program is to read the header for the MP3 file. The header makes up the first 
32 bits of a single frame of audio and contains information about how the audio frame should be played.

Read up on the frame header: [mp3-tech.org](http://www.mp3-tech.org/programmer/frame_header.html)

In order to find the first frame header, I will use the SIZE pulled from the file's ID3 tag, which
tells us the length of the tag itself. Audio will start after the tag, so I need to start reading SIZE bytes 
into the file.

At the moment I am printing info about the ID3 tag by converting the raw buffer contents and formatting with
`printf()`, but I'll have to make this repeatable so that it happens dynamically for whatever file is present 
on the SD card. I'm sketching this out in my head a bit, but two struct ideas have come to mind.

First scheme:
- A ID3 tag struct that contains only the info from the TAG itself (version, revision, flags, size)
- An MP3 struct which contains the file pointer, the ID3 tag as a member, and other file info TBD

I haven't decided how deep I'll be going in terms of compatibility with the ID3 versions. It's possible that I'll only use the SIZE portion and then start playing the audio file itself. That makes the separate ID3 struct type a bit overkill. That's where the second scheme comes in.

Second scheme:
- One `MP3_t` struct that contains only the tag size (converted to int), then other file info and items from the header.

The reason which scheme to use isn't quite clear to me yet is that I don't quite know what I need for the MP3_t struct. I've inferred that I'll need the FIL object, the pointer to the file contents, the tag size, and perhaps a FILINFO member. I have a bit more reading to do.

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
