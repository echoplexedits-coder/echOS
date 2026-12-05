export default {
  async fetch(request, env) {
    const url = new URL(request.url);
    // Serve the ISO and other assets directly from ASSETS.
    const response = await env.ASSETS.fetch(request);
    if (response.status === 404) {
      // SPA fallback: serve index.html for unknown routes.
      return env.ASSETS.fetch(new Request(new URL('/index.html', request.url), request));
    }
    return response;
  }
};