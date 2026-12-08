# Tool windows: markup and data

An extension's tool window is declared in its manifest, so it's on a bar (and keeps its place in the layout) before
the extension starts:

```json
"toolWindows": [{ "id": "hello.panel", "title": "Hello", "icon": "info", "dock": "right" }]
```

- `id` starts with the pack's id and a dot. Showing it is the command `view.tool.<id>`.
- `icon` is one of the kit's icons by name (`info`, `folder`, `tool`, ...; `tool` if none is given), or an `.svg` in
  the pack's folder (`"icons/panel.svg"`).
- `dock` is `left`, `right` (the default) or `bottom`.

The extension fills it with `window.set-panel(id, markup, data)`, and changes the data with
`window.update-panel(id, data)`. What the user does in it comes to its `on-panel-event(panel, name, value)`, and so do
`shown` and `hidden` when the window is shown or hidden: a window can wait until it's first shown to fill itself.

## Markup

Not RML, or HTML: a few elements of CodeMan's own, each one of the kit's components or a layout. A tool window
looks and behaves like the rest of CodeMan's, and an extension can't style it, place anything outside it, or load
files through it.

```xml
<column gap="small">
  <row align="between">
    <text style="title">Clicked {{count}} times</text>
    <button variant="secondary" on-click="add">Add one</button>
  </row>
  <field name="query" placeholder="Filter" value="{{query}}" on-change="filter"/>
  <for each="fruit in fruits">
    <item title="{{fruit}}" detail="#{{index}}" on-click="open" value="{{fruit}}"/>
  </for>
  <if not="fruits"><text tone="muted">Nothing matches {{query}}</text></if>
</column>
```

Markup is XML: attributes in quotes, `&lt;` `&gt;` `&amp;` `&quot;` `&apos;` and `&#...;` for characters, comments
allowed, nothing else (no `<!DOCTYPE>`, no `<?...?>`). An unknown element or attribute is an error that says which,
and on what line. What's at the top is in a column.

| Element | Attributes | Holds | It's |
| --- | --- | --- | --- |
| `column` | `gap` (none, small, medium, large), `align` (start, center, end) | elements | a vertical stack |
| `row` | `gap`, `align` (start, center, end, between), `wrap` | elements | a horizontal one |
| `text` | `style` (body, title, caption, label, code), `tone` (muted, faint, error, warning, success, accent) | text | text |
| `button` | `variant` (primary, secondary, ghost, danger), `icon`, `on-click`, `value`, `disabled` | text | a button |
| `field` | `name`, `label`, `placeholder`, `value`, `on-change`, `on-submit`, `disabled` | nothing | a text field |
| `checkbox`, `switch` | `label`, `checked`, `on-change`, `disabled` | nothing | a check box, a switch |
| `dropdown` | `options` (a path to a list), `value`, `placeholder`, `on-change`, `disabled` | nothing | a choice of one |
| `item` | `title`, `detail`, `icon`, `on-click`, `value`, `selected`, `disabled` | elements (on its right) | a row of a list |
| `notice` | `kind` (info, success, warning, error), `title` | text | a notice |
| `badge` | `tone` (accent, success, warning, danger, neutral) | text | a badge |
| `progress` | `value` (0 to 1; none for one that doesn't know) | nothing | a progress bar |
| `separator` | | nothing | a line |
| `empty` | `title`, `text`, `icon`, `action`, `on-action` | nothing | an empty state, with a button if `action` |
| `for` | `each` ("name in path") | elements | its children for each item of a list |
| `if` | `test` or `not` (a path) | elements | its children, or nothing |

Icons are the kit's, by name. `disabled`, `checked` and `selected` are on when they're `true`.

## Data

A JSON object. `{{path}}` in text or an attribute is the value there: `user.name`, `files.0`. Inside a `<for>`, the
loop's variable comes first (`{{file.name}}`), with `{{index}}` for the item's place from 0; an inner loop's come
before an outer's. A path that leads nowhere is empty text. Strings are themselves, numbers and `true`/`false` are
written out, and lists and objects are JSON.

`<if test="path">` keeps its children when the value is there and isn't `false`, `0`, `""`, `[]` or `{}`;
`<if not="path">` when it is. A `dropdown`'s `options` is a list of strings, or of `{"value": ..., "label": ...}`.

## Events

| Element | Sends | With |
| --- | --- | --- |
| `button`, `item` | `on-click` | its `value` |
| `field` | `on-change` as it's typed, `on-submit` on Enter | the text |
| `checkbox`, `switch` | `on-change` | `true` or `false` |
| `dropdown` | `on-change` | the option's value |
| `empty` | `on-action` | nothing |
| the window | `shown`, `hidden` | nothing |

A field's `on-change` while the extension is busy comes once, with the latest text. A field keeps what's typed in
it, and the keyboard focus, through `update-panel`, unless the new data changes its `value`.

## Limits

256 KB of markup, 4 MB of data, elements nested 32 deep, 5,000 elements once the loops are done (a dropdown's
options count), 200,000 steps of rendering (each element, piece of text and turn of a loop), and 8 MB of text filled
in: more is an error, and the window keeps what it had.
