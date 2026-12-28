float dot3(vec3 a, vec3 b)
{
	/* llvmpipe's GL reduction starts at Z. A one-ulp difference can
	   move a nearest sample to the adjacent texel. */
	if (llvmpipe)
	{
		precise vec3 p = a * b;
		precise float value = p.x + (p.y + p.z);
		return value;
	}
	return dot(a,b);
}
