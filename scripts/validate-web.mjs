import fs from "node:fs";

const html = fs.readFileSync(new URL("../main/web/index.html", import.meta.url), "utf8");
const scriptMatch = html.match(/<script>([\s\S]*?)<\/script>/);
if (!scriptMatch) {
  throw new Error("Bloco JavaScript não encontrado em main/web/index.html");
}

// Compila sem executar. Isso detecta erros de sintaxe na interface embutida.
new Function(scriptMatch[1]);
console.log("main/web/index.html localizado e JavaScript válido.");
