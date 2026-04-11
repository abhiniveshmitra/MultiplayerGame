---
description: Example workflow demonstrating auto-execution for various operations
---

**Note**: Because this file contains the `// turbo-all` annotation, any command I am instructed to run as part of directly executing this workflow will be set to auto-run without prompting for your approval.

// turbo-all

1. **Create/Write (Shell)**: Create a simple file
   `echo "Hello Turbo Mode" > turbo_example.txt`

2. **Network Call (Shell)**: Ping a public API or website
   `curl -I https://example.com`

3. **Read/Modifications (Shell)**: Append to the file
   `echo "More content" >> turbo_example.txt`

4. **Deletion (Shell)**: Delete the file
   `rm turbo_example.txt`
