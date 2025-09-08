## README.md

Put this file at `pm-runner/README.md`:

```markdown
# Postman Runner in C

This project is a **Postman Collection Runner** written in pure C with:
- **Postman collection** + **environment** JSON support
- **Pre-request** and **Test** scripts executed using Duktape (embedded JavaScript)
- **SQLite** database storing run results with Pass/Fail segregation
- Works on **Linux (Ubuntu/Fedora/Arch)** and **macOS**
- No external dependencies at runtime beyond system libraries (e.g., libcurl)

---

## Project Layout

```

pm-runner/
src/
main.c
query\_tool.c
duktape.c/h
cJSON.c/h
sqlite3.c/h
data/
postman\_collection.json
postman\_environment.json
build/
(created after build)
Makefile
README.md
setup.sh

````

---

## Setup Instructions

1. **Clone the repository** (or extract the source):
```bash
git clone <this-repo> pm-runner
cd pm-runner
````

2. **Run setup script** to install dependencies & download required C libraries:

```bash
chmod +x setup.sh
./setup.sh
```

3. **Build the project**:

```bash
make
```

4. **Run the Postman runner**:

```bash
./build/pmrunner --collection data/postman_collection.json --env data/postman_environment.json
```

5. **Query run results**:

```bash
./build/querytool build/results.db --summary --failures
./build/querytool build/results.db --csv results.csv
```

---

## Example Output

```
=== GetTest ===
GET https://httpbin.org/get -> 200
[PASS] Status 200
Summary: total=1 pass=1 fail=0
```

---

## Example Database Queries

```sql
-- View all runs
SELECT * FROM runs;

-- View failed tests
SELECT * FROM results WHERE status='FAIL';
```

---

## Supported OS

* **Ubuntu/Debian**
* **Fedora/RHEL/CentOS**
* **Arch Linux**
* **macOS**

---
# Author
Piyush Parashar