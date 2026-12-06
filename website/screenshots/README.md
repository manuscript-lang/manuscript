# Documentation screenshots

Screenshots live in `website/static/images/`, with a `-dark` variant next to each light image. A page embeds one with ordinary Markdown, and the `render-image` hook picks the variant for the reader's theme:

```markdown
![Alt text that says what the picture shows](/images/code-map-review.png "Optional caption")
```

Alt text is required and the path must start with `/images/`; the book build fails otherwise.

Regenerate the code-map screenshots from the sample project in `website/screenshots/codemap/` (`change.patch` turns its `before` state into the checked-in source):

```sh
mn map website/screenshots/codemap/mn.toml --format html --diff website/screenshots/codemap/change.patch -o map.html
node website/screenshots/capture.cjs map.html "code-map-review=place_order:Call order" "code-map-calls=run_command:Overview"
```

The script needs Playwright with Chromium on the machine that runs it; the repository does not depend on it. Reduce each PNG before committing (for example to 128 colors); screenshots are about 150 KB.

## Feature screencast

`website/static/images/screencast.gif` is the docs home screencast and is reusable in the README. Regenerate it with a built `ms` (add `--mp4 out.mp4` for a social-media video; needs ffmpeg):

```sh
python3 website/screenshots/screencast.py --ms .artifacts/build/ci/src/cli/ms
```

Scenes and captions are listed in `SCENES` in the script; sources live in `website/screenshots/screencast/`. Every command runs for real, so the output shown is current compiler output. The script needs Python 3 with Pillow and DejaVu Sans Mono (not project dependencies). Re-run it when a shown diagnostic or command output changes.
