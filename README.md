# OpenFlights Air Travel Database — C++ Web Front End

CIS 22C Extra Credit · Selene Cortes · De Anza ID 20392607

## Run it on your Mac

Open **Terminal** and run each step in order.

**1. Install the C++ compiler** (one time only; skip this if `clang++ --version` already works):
```bash
xcode-select --install
```

**2. Set up the project folder.** Put `main.cpp`, `Makefile` and `README.md` in one folder, for example `~/airtravel`, then:
```bash
cd ~/airtravel
mkdir -p data
cd data
curl -LO https://raw.githubusercontent.com/jpatokal/openflights/master/data/airlines.dat
curl -LO https://raw.githubusercontent.com/jpatokal/openflights/master/data/airports.dat
curl -LO https://raw.githubusercontent.com/jpatokal/openflights/master/data/routes.dat
cd ..
```
(These are the same files linked from openflights.org/data.php. Keep the file names all lowercase.)

**3. Build and run:**
```bash
make
./airtravel
```
You should see the airline, airport and route counts, followed by `Serving on http://localhost:8080`.

**4. Open the site:** go to **http://localhost:8080** in your browser. To stop the server, press `Ctrl+C` in Terminal.

## Features

| Assignment item | Where to find it in the site | API endpoint |
|---|---|---|
| 1.1 Airline by IATA | Lookup tab | `/api/airline?iata=AA` |
| 1.2 Airport by IATA | Lookup tab | `/api/airport?iata=SFO` |
| 2.1a Airline → airports by # routes | Route Reports tab | `/api/report/airline-airports?iata=AA` |
| 2.1b Airport → airlines by # routes | Route Reports tab | `/api/report/airport-airlines?iata=SFO` |
| 2.2a All airlines by IATA | All Airlines tab | `/api/airlines` |
| 2.2b All airports by IATA | All Airports tab | `/api/airports` |
| 2.3 Get ID | Get ID tab | `/api/id` |
| IV.1 Get Code (extension) | Get Code button | `/code` |

Every report table has a **Download CSV** button.

**Notes:**
- IATA codes can be typed in upper- or lowercase.
- Some airline IATA codes are shared by more than one airline in the OpenFlights data. A lookup shows the airline with the most routes first, then lists the others that share the code.
- Internal OpenFlights ID numbers are never shown, as the assignment requires. Every other field is shown.

## Troubleshooting

- **`bind: Address already in use`:** another copy of the server is still running. Stop it with `Ctrl+C`, or use a different port: `PORT=8081 ./airtravel`
- **`cannot open data/airlines.dat`:** run `./airtravel` from the project folder, and make sure the three `.dat` files are inside `data/`.
- **Get Code says `main.cpp not found`:** run the server from the folder that contains `main.cpp`.

## Host it online for free (Render)

The `Dockerfile` builds the server on Linux, so it runs on any host that supports Docker.

1. Create a free account at **github.com**. Make a new **public** repository named `skyindex`.
2. Click **"uploading an existing file"** on the repository page. Drag in `main.cpp`, `Makefile`, `README.md`, `Dockerfile` **and the whole `data` folder**, then click **Commit changes**.
3. Create a free account at **render.com** by signing in with GitHub.
4. Choose **New → Web Service**, then pick your `skyindex` repository. Render detects the Dockerfile on its own.
5. Set **Instance Type** to **Free**, then click **Deploy**. The first build takes a few minutes.
6. Render gives you a link like `https://skyindex-xxxx.onrender.com`. That's the URL to post on Canvas.

**Note:** if nobody visits the site for 15 minutes, the free plan puts it to sleep. The next visitor then waits about a minute while it starts up again. After that, it's fast.

## Option B: share your laptop with ngrok (full credit, not extra credit)

```bash
brew install ngrok            # needs Homebrew (brew.sh)
ngrok config add-authtoken <your token from ngrok.com>
ngrok http 8080               # with ./airtravel already running in another Terminal tab
```
ngrok prints an `https://….ngrok-free.app` link. It only works while your laptop is awake and both programs are running.
