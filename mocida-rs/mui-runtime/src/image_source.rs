//! Document-relative fallback for the SDL Image widget.
//! Keep existing bundle, virtual, web and working-directory paths intact.
use std::borrow::Cow;
use std::path::Path;

pub(super) fn resolve<'a>(source: &'a str, root: Option<&Path>) -> Cow<'a, str> {
    #[cfg(target_arch = "wasm32")]
    {
        let _ = root; // Desktop document roots are not Emscripten virtual paths.
        Cow::Borrowed(source)
    }
    #[cfg(not(target_arch = "wasm32"))]
    {
        use std::path::Component;

        let Some(root) = root else {
            return Cow::Borrowed(source);
        };
        let path = Path::new(source);
        if source.is_empty()
            || source.contains([':', '\\', '\0'])
            || !path
                .components()
                .all(|part| matches!(part, Component::CurDir | Component::Normal(_)))
        {
            return Cow::Borrowed(source);
        }

        let candidate = root.join(path);
        // Keep the legacy C candidate order. This also avoids a syscall on
        // the binary path for non-existent files in the document directory.
        if !candidate.is_file() || path.is_file() {
            return Cow::Borrowed(source);
        }
        if std::env::current_exe().ok().is_some_and(|exe| {
            exe.parent().is_some_and(|dir| {
                dir.join(path).is_file()
                    || (cfg!(target_os = "macos")
                        && dir.file_name().is_some_and(|name| name == "MacOS")
                        && dir.parent().is_some_and(|contents| {
                            contents.join("Resources").join(path).is_file()
                        }))
            })
        }) {
            return Cow::Borrowed(source);
        }

        // Unlike a caller's existing CWD or executable-relative asset,
        // this fallback must not expose an out-of-tree target via a symlink.
        let Some(canonical) = contained_file(root, &candidate) else {
            return Cow::Borrowed(source);
        };
        match canonical.to_str() {
            Some(path) => Cow::Owned(path.to_owned()),
            None => Cow::Borrowed(source),
        }
    }
}

#[cfg(not(target_arch = "wasm32"))]
fn contained_file(root: &Path, candidate: &Path) -> Option<std::path::PathBuf> {
    let root = root.canonicalize().ok()?;
    let target = candidate.canonicalize().ok()?;
    (target.starts_with(root) && target.is_file()).then_some(target)
}

#[cfg(all(test, not(target_arch = "wasm32")))]
mod tests {
    use super::*;

    #[test]
    fn resolves_project_image_without_changing_the_working_directory() {
        let before = std::env::current_dir().unwrap();
        let root = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../mui/examples");
        let source = "assets/native-studio/orbit.png";
        let resolved = resolve(source, Some(&root));
        assert!(Path::new(resolved.as_ref()).is_file());
        assert!(Path::new(resolved.as_ref()).is_absolute());
        assert_eq!(
            std::fs::canonicalize(resolved.as_ref()).unwrap(),
            std::fs::canonicalize(root.join(source)).unwrap()
        );
        assert_eq!(std::env::current_dir().unwrap(), before);
        assert_eq!(resolve(source, None), source);
    }

    #[test]
    fn canonical_fallback_never_exposes_a_sibling_or_missing_file() {
        let crate_dir = Path::new(env!("CARGO_MANIFEST_DIR"));
        let root = crate_dir.join("../../mui/examples");
        assert!(contained_file(&root, &root.join("native_studio.mui")).is_some());
        assert!(contained_file(&root, &crate_dir.join("Cargo.toml")).is_none());
        assert!(contained_file(&root, &root.join("nonexistent-sibling.png")).is_none());
    }

    #[test]
    #[cfg(unix)]
    fn rejects_escaping_and_dangling_symlinks_without_rewriting_legacy_source() {
        use std::fs;
        use std::os::unix::fs::symlink;
        use std::time::{SystemTime, UNIX_EPOCH};

        let unique = SystemTime::now()
            .duration_since(UNIX_EPOCH)
            .unwrap()
            .as_nanos();
        let base =
            std::env::temp_dir().join(format!("mocida-image-{}-{unique}", std::process::id()));
        let root = base.join("document");
        fs::create_dir_all(&root).unwrap();
        struct Cleanup(std::path::PathBuf);
        impl Drop for Cleanup {
            fn drop(&mut self) {
                let _ = fs::remove_dir_all(&self.0);
            }
        }
        let _cleanup = Cleanup(base.clone());
        let outside = base.join("private.png");
        fs::write(&outside, b"test").unwrap();
        symlink(&outside, root.join("escaping.png")).unwrap();
        symlink(base.join("does-not-exist.png"), root.join("dangling.png")).unwrap();
        fs::write(root.join("normal.png"), b"test").unwrap();
        symlink(root.join("normal.png"), root.join("inside.png")).unwrap();
        assert!(matches!(
            resolve("escaping.png", Some(&root)),
            Cow::Borrowed("escaping.png")
        ));
        assert!(matches!(
            resolve("dangling.png", Some(&root)),
            Cow::Borrowed("dangling.png")
        ));
        assert!(matches!(resolve("inside.png", Some(&root)), Cow::Owned(_)));
    }

    #[test]
    fn leaves_urls_absolute_paths_missing_and_parent_traversal_to_the_host() {
        let root = Path::new(env!("CARGO_MANIFEST_DIR"));
        for source in [
            "",
            "assets/missing-demo.png",
            "mocida://asset",
            "https://example.test/tile.png",
            "data:image/png;base64,AA",
            "/tmp/tile.png",
            r"C:\images\tile.png",
            "assets/../tile.png",
            "../Cargo.toml",
            r"..\Cargo.toml",
        ] {
            assert!(matches!(resolve(source, Some(root)), Cow::Borrowed(s) if s == source));
        }
    }
}
