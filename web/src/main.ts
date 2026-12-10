// IBM Plex is bundled (OFL, licences in public/licenses/): the page makes no third-party requests.
import "@fontsource/ibm-plex-mono/latin-400.css";
import "@fontsource/ibm-plex-mono/latin-500.css";
import "@fontsource/ibm-plex-sans/latin-400.css";
import "@fontsource/ibm-plex-sans/latin-500.css";
import { mount } from "svelte";
import App from "./App.svelte";
import "./app.css";
import { store } from "./lib/store.svelte";

const root = document.getElementById("root");
if (!root) throw new Error("index.html has no #root");
mount(App, { target: root });

// A share link (#lks=...) loads its looks, at start and when pasted into this tab.
void store.openFragment();
window.addEventListener("hashchange", () => void store.openFragment());
