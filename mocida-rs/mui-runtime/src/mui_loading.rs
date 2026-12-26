//! Parse independent MUI files on a bounded set of workers. Only the calling
//! thread resolves imports, in the same depth-first order as the normal loader.
use mui_syntax::{ast::Document, loader::Loaded};
use std::collections::{HashMap, HashSet};
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicUsize, Ordering};

fn parse_file(path: &Path) -> std::io::Result<Document> {
    std::fs::read_to_string(path).map(|src| mui_syntax::parse(&src))
}

/// Load a document and resolve its imports. Small documents, wasm, and
/// single-core machines use the syntax crate's sequential path.
pub fn load_from(source: &str, entry_path: &Path) -> Loaded {
    let workers = std::thread::available_parallelism().map_or(1, |n| n.get().min(6));
    if cfg!(target_arch = "wasm32") || workers == 1 || source.matches("import ").take(4).count() < 4
    {
        return mui_syntax::loader::load_from(source, entry_path);
    }
    let entry = mui_syntax::parse(source);
    let root = entry_path.parent().unwrap_or(Path::new(""));
    let mut paths: Vec<_> = entry
        .imports
        .iter()
        .filter(|i| i.kind.is_mui())
        .map(|i| root.join(&i.path))
        .collect();
    paths.sort();
    paths.dedup();
    paths.sort_by_cached_key(|p| std::cmp::Reverse(p.metadata().map_or(0, |m| m.len())));
    let next = AtomicUsize::new(0);
    let parse_batch = || {
        let mut result = Vec::new();
        while let Some(path) = paths.get(next.fetch_add(1, Ordering::Relaxed)) {
            if let Ok(doc) = parse_file(path) {
                result.push((path.clone(), doc));
            }
        }
        result
    };
    let mut docs: HashMap<PathBuf, Document> = std::thread::scope(|scope| {
        let tasks: Vec<_> = (1..workers.min(paths.len()))
            .filter_map(|_| {
                std::thread::Builder::new()
                    .stack_size(8 << 20)
                    .spawn_scoped(scope, parse_batch)
                    .ok()
            })
            .collect();
        let mut docs = parse_batch();
        for task in tasks {
            // A failed worker's missing documents are retried by the caller.
            if let Ok(batch) = task.join() {
                docs.extend(batch);
            }
        }
        docs.into_iter().collect()
    });

    let mut queue: Vec<_> = entry
        .imports
        .iter()
        .map(|i| (root.to_owned(), i.clone()))
        .collect();
    let mut sources = vec![entry_path
        .canonicalize()
        .unwrap_or_else(|_| entry_path.to_owned())];
    let mut visited = HashSet::from([sources[0].clone()]);
    let mut warnings = Vec::new();
    let mut selected = HashMap::new();
    while let Some((base, import)) = queue.pop() {
        let path = base.join(&import.path);
        let canonical = match path.canonicalize() {
            Ok(p) => p,
            Err(_) => return mui_syntax::loader::load_from(source, entry_path),
        };
        let first = visited.insert(canonical.clone());
        if first {
            sources.push(canonical);
        }
        if !import.kind.is_mui() {
            if std::fs::read_to_string(&path).is_err() {
                return mui_syntax::loader::load_from(source, entry_path);
            }
            continue;
        }
        if !docs.contains_key(&path) {
            let Ok(doc) = parse_file(&path) else {
                return mui_syntax::loader::load_from(source, entry_path);
            };
            docs.insert(path.clone(), doc);
        }
        let doc = &docs[&path];
        for e in &doc.errors {
            warnings.push(format!("{}: {}", import.path, e.message));
        }
        for name in &import.names {
            if doc.views.iter().any(|v| &v.name == name) {
                selected.insert(name.clone(), path.clone());
            } else {
                warnings.push(format!("`{}` not found in {:?}", name, import.path));
            }
        }
        if first {
            let parent = path.parent().unwrap_or(Path::new(""));
            queue.extend(doc.imports.iter().map(|i| (parent.to_owned(), i.clone())));
        }
    }
    // Move each winning view, even for large scenes with thousands of nodes.
    let mut components = HashMap::new();
    for (path, doc) in docs {
        for v in doc.views {
            if selected.get(&v.name) == Some(&path) {
                components.entry(v.name.clone()).or_insert(v);
            }
        }
    }
    Loaded {
        entry,
        components,
        sources,
        warnings,
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn nested_imports_keep_resolution_order_and_diagnostics() {
        let dir = std::env::temp_dir().join(format!("mui-imports-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let path = dir.join("main.mui");
        let src = r#"import { Item } from "./a.mui"
import { Item, Missing } from "./b.mui"
import { Second } from "./a.mui"
import { Third } from "./c.mui"
view Main() {}"#;
        std::fs::write(&path, src).unwrap();
        std::fs::write(
            dir.join("a.mui"),
            r#"import { Third } from "./c.mui"
view Item() { Text("a") }
view Second() {}"#,
        )
        .unwrap();
        std::fs::write(dir.join("b.mui"), r#"view Item() { Text("b") }"#).unwrap();
        std::fs::write(
            dir.join("c.mui"),
            r#"import { Item } from "./a.mui"
view Third() {}"#,
        )
        .unwrap();
        for source in [
            src.to_owned(),
            format!(
                r#"{src}
import {{ D }} from "./absent.mui""#
            ),
        ] {
            let expected = mui_syntax::loader::load_from(&source, &path);
            let got = load_from(&source, &path);
            assert_eq!(expected.sources, got.sources);
            assert_eq!(expected.warnings, got.warnings);
            assert_eq!(got.components.len(), 3);
            for (name, view) in expected.components {
                assert_eq!(format!("{view:?}"), format!("{:?}", got.components[&name]));
            }
        }
        for file in ["main.mui", "a.mui", "b.mui", "c.mui"] {
            std::fs::remove_file(dir.join(file)).unwrap();
        }
        std::fs::remove_dir(dir).unwrap();
    }
}
