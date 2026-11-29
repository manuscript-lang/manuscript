[Wiki](../index.md) › [Tooling and docs](index.md)

# Polish the documentation design without expanding its prose

Decision: the user selected Tailwind CSS and Vercel as documentation design references and asked not to add filler. Keep the landing page one centered hero (headline, concise technical subline, install command, buttons, platforms) followed by a runnable example and compact technical proof points. On 2026-11-29 Chinmay unified the README and website hero headline on **"Simple like Go. Safe and fast like Rust."** with **"A compiled language for code written by agents."** as the subline, emphasizing concise technical depth without bloating the reading experience.

Apply when: redesigning the documentation shell or overview, or extending its visual system.
Evidence: the user's documentation redesign correction; [Tailwind docs](https://tailwindcss.com/docs/installation/using-vite); [Vercel docs](https://vercel.com/docs); [site-owned visual system](../../../website/assets/_custom.scss); [overview presentation](../../../website/layouts/_shortcodes/docs-home.html).
Verify: inspect desktop and narrow mobile renders in both themes; the first action and example remain readable with brief supporting copy. This records the requested direction; verify its implementation in the checkout being edited.
Verify: compare authored Markdown with the base branch, keep semantic changes out of visual work, check desktop and mobile reading pages, and run the strict Hugo build with a repository URL prefix (`make book-check`). Verify actual token colors in light and dark mode, unchanged copied text, and plain terminal output.

Decision: generated HTML code maps share the public site’s warm cream/orange light palette and espresso/orange dark palette. Keep ownership, mutation, effects, and asynchronous steps distinguishable from the brand accent; the offline map must not acquire network font or asset dependencies. The [theme regression](../../../tests/docs/diagram/theme.test.cjs) checks site-token alignment, both dark selectors, and text contrast. Refresh the real [documentation screenshots](../../../website/screenshots/README.md) when the map changes; static color checks do not establish visual quality.
