window.APP_CONFIG = {
  GOOGLE_MAPS_API_KEY: "", // injected from .env by serve.js
  API_BASE_URL: "/api",
  USE_MOCK_API: true, // set false once the real API exists
  REFRESH_MS: 15000,
  HEAT_OPACITY: 0.45, // 0 (invisible) to 1 (opaque) for the person heatmap
  MAP_CENTER: { lat: 44.6488, lng: -63.5752 },
};
