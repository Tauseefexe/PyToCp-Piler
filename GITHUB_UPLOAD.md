# Publishing the PyToCp-Piler repository

This prepared directory is a source snapshot with no `.git` history or remote configuration. It has not been published or connected to a GitHub account.

1. Create an empty repository on GitHub.
2. This copy includes an MIT `LICENSE`; confirm you have authority to license all included material under those terms and preserve any required third-party notices before publishing.
3. Extract `PyToCp-Piler-github-upload.zip` or use this directory's contents, then open a terminal at the repository root and run:

   ```sh
   git init -b main
   git add .
   git commit -m "Prepare PyToCp-Piler repository"
   git remote add origin <URL shown by GitHub for your new repository>
   git push -u origin main
   ```

The GitHub Actions workflow in `.github/workflows/ci.yml` builds the Linux compiler and runs the CPython differential suite on pushes and pull requests. The source archive deliberately omits generated binaries, scratch files, and the separate `PyToCp-Piler.zip` source distribution; publish that separately as a GitHub Release if desired.
