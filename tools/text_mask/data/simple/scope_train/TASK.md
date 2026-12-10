# Scope labelling task (look-only)

Each sheet (scope_train/sheet_NNN.jpg, 1920 px wide) holds up to four pictures. Above each is "item N elements K".
In each picture every labelled text element has a thin green box and a small yellow number (an element is often one
character or one word; neighbouring elements usually belong to one text).

Decide for every element whether it is IN SCOPE or IGNORE.

IN SCOPE (the product must find these):
- subtitles and dialogue captions (any position, any language, upright ones too);
- post-produced captions: names, places, roles, explanatory captions and emphasised words an editor put over the
  footage; opening or closing cast credits; a date or "REC" style overlay that belongs to the video's own look;
- titles, including a large title in the middle of the picture or on a title card;
- the decoration that belongs to these (brackets, quotation marks, short bars and dots beside them);
- corner logos, channel or station marks, a show's logo.

IGNORE (overlay text the product does not need):
- a whole page of slide text, document text, code, tables, chart and diagram labels, UI of a program or game,
  a screen recording's interface text;
- signatures of an artist, copyright lines ("(c) ... All Rights Reserved"), stock-site or creator watermarks
  (often faint, repeated or across the picture), an account handle stamped on the picture;
- danmaku (bullet comments flying over a video), timecodes, counters, tiny status text;
- the body text of a poster, an advert or an infographic; call-out labels that point at parts of the picture.

Judgement hints: a watermark is a mark of who owns or made the picture, often translucent; a corner logo of a
channel or programme is IN SCOPE. On a still artwork or photo (not a video frame), a small artist name, site name
or copyright line at the edge is a signature/watermark: IGNORE; a big designed title on it is IN SCOPE. When a
picture is one text page (slide, poster, document), all its elements are IGNORE except a channel logo and real
subtitles laid over it. If you cannot tell, put the item under "unsure" and leave its elements in scope.

Output: JSON, only items that have at least one IGNORE element:
{"sheets_read": N, "ignore": {"<item>": [element numbers] or "all"}, "unsure": [item numbers],
 "notes": "one or two sentences on what kinds you ignored"}
Write nothing else anywhere and nothing to drive C:.
