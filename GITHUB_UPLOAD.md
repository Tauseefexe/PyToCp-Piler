# Upload PyToCp-Piler to GitHub

The ready-to-upload source archive is **`PyToCp-Piler-GitHub-Upload.zip`**. It contains the current project under one `PyToCp-Piler/` folder and excludes `.git`, build output, scratch files, generated C++, executables, and older ZIP archives.

## Recommended: extract and push with Git

GitHub does not unpack a project ZIP into repository files through the web file uploader. Extract the archive, then push the directory as a Git repository:

```sh
unzip PyToCp-Piler-GitHub-Upload.zip
cd PyToCp-Piler
git init -b main
git add .
git commit -m "Initial PyToCp-Piler project import"
git remote add origin https://github.com/YOUR-ACCOUNT/YOUR-REPOSITORY.git
git push -u origin main
```

Replace `YOUR-ACCOUNT/YOUR-REPOSITORY` with the repository you create on GitHub. If Git asks you to configure your name or email, set those values for your own Git account before committing.

## Using GitHub’s website

1. Create an empty repository on GitHub.
2. Extract the ZIP on your computer.
3. Upload the extracted files and folders with Git, GitHub Desktop, or another Git client. Do not upload the ZIP as if it were the source tree; GitHub will store it as one archive file.
4. To publish the included landing page, open **Settings → Pages**, choose **Deploy from a branch**, select the default branch and `/docs` folder, then save.

The ZIP is also suitable as a downloadable GitHub Release asset after the repository is created.

## Before publishing

- Review `README.md`, `DOCUMENTATION.md`, and `CONTRIBUTING.md`.
- Choose and add the project’s intended `LICENSE` file. This archive does not invent a license.
- The archive excludes generated build/test artifacts; build the compiler with `make native` or `build.bat` after extracting it.
