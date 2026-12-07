// ERROR 10: p.z undefined (type Point has no field z)
package main

import "fmt"

type Point struct{ x, y int }

func main() {
	var p Point
	fmt.Println(p.z)
}
