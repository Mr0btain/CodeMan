//! Word Count: the focused document's words in the status bar, and Count Words (Tools menu, Ctrl+Alt+W) for the
//! selection. A starting point for an extension in Rust: rename it in codeman-extension.json, then replace what's
//! here.
//!
//! The functions CodeMan calls are the `Guest` trait's, at the end. What CodeMan offers is in the
//! `codeman::extension` modules, made from wit/extension.wit (see the SDK's guide for each call).

wit_bindgen::generate!({
    path: "wit",
    world: "extension",
});

use codeman::extension::types::{EventKinds, Level, Position};
use codeman::extension::{host, window, workspace};

const STATUS_ID: &str = "wordcount.status";
const COUNT_COMMAND: &str = "wordcount.count";

/// Words in `text`: runs of bytes that aren't ASCII whitespace
fn count_words(text: &[u8]) -> usize {
    text.split(u8::is_ascii_whitespace).filter(|word| !word.is_empty()).count()
}

/// The byte offset of a line and column (a byte count) in `text`
fn offset_of(text: &str, at: &Position) -> usize {
    let mut offset = 0;
    for _ in 0..at.line {
        match text[offset..].find('\n') {
            Some(end) => offset += end + 1,
            None => return text.len(),
        }
    }
    (offset + at.column as usize).min(text.len())
}

fn plural(n: usize, what: &str) -> String {
    format!("{n} {what}{}", if n == 1 { "" } else { "s" })
}

/// Shows the focused document's count in the status bar, or nothing if no editor has focus
fn update_status() {
    let Some(selection) = workspace::current_selection() else {
        window::set_status(STATUS_ID, "", "", None);
        return;
    };
    if let Ok(text) = workspace::read_file(&selection.path) {
        window::set_status(
            STATUS_ID,
            &plural(count_words(text.as_bytes()), "word"),
            "Words in this document; click to count the selection",
            Some(COUNT_COMMAND),
        );
    }
}

struct WordCount;

impl Guest for WordCount {
    /// Called once, when CodeMan starts the extension. The commands in the manifest are already there
    fn activate() -> Result<(), String> {
        workspace::subscribe(EventKinds::OPENED | EventKinds::CHANGED | EventKinds::CLOSED);
        update_status();
        Ok(())
    }

    fn run_command(id: String) -> Result<(), String> {
        if id != COUNT_COMMAND {
            return Err(format!("no command {id}"));
        }
        let selection = workspace::current_selection().ok_or("Open a file to count its words")?;
        let text = workspace::read_file(&selection.path)?;
        let (mut from, mut to) = (offset_of(&text, &selection.anchor), offset_of(&text, &selection.caret));
        if from > to {
            std::mem::swap(&mut from, &mut to);
        }
        // Nothing selected: the whole document
        let message = if from == to {
            format!("{} in this document", plural(count_words(text.as_bytes()), "word"))
        } else {
            format!("{} selected", plural(count_words(&text.as_bytes()[from..to]), "word"))
        };
        host::show_message(Level::Info, &message);
        Ok(())
    }

    /// Called on the extension's own thread, for what it subscribed to in `activate`
    fn on_event(_event: Event) {
        update_status();
    }

    /// For tool windows ("toolWindows" in the manifest). This extension has none
    fn on_panel_event(_panel: String, _name: String, _value: String) {}
}

export!(WordCount);
