import { createRoot } from "react-dom/client";
import GamePage from "./page";
import "./globals.css";

createRoot(document.getElementById("game")!).render(<GamePage />);
